# CoreX Remote CUDA Runtime 周报

这周是在前面已经跑通的 Remote CUDA 主链上继续补接口、补资源管理和补验证。当前应用仍然通过独立的 `libcorex_remote_cudart.so.1` 发起调用，Client 经 CRX9/V3 TCP 连接到独立的 `runtime_server`，Server 再通过 CoreX Driver 在 MR-V100 上执行。工作重点已经从“链路能不能跑通”转到“哪些接口可以稳定交付、哪些接口只能交付有限语义，以及这些结论有没有实验依据”。

## 目前完成情况

前期主链已经具备以下能力：Client / Server 请求和响应、远程显存申请与释放、H2D 和 D2H 传输、Stream / Event、编译器生成 Kernel 的注册和普通 `kernel<<<...>>>` 启动、CoreX Driver 真机执行，以及独立 Runtime 库的构建和安装。连接断开后的资源失效、ServerSession 会话隔离、旧对象回收、失败重连和多线程访问也已经有对应处理。

这周主要继续扩展常用 Runtime API，并把前面比较分散的实现收进统一台账和生成流程。当前兼容性台账共梳理了 266 个 public CUDA Runtime API，分类如下：

| 分类 | 数量 | 当前含义 |
| --- | ---: | --- |
| 完整实现 | 107 | 在当前远程架构和 CoreX 后端上完成，并有对应验证 |
| 部分实现 | 75 | 常用路径可用，但保留明确的语义或使用范围限制 |
| 阻塞 | 63 | 当前缺少硬件条件、对象前置条件或可靠的跨进程生命周期方案 |
| 后端不支持 | 13 | 已做 CoreX 原生探测，后端返回不支持或过时错误 |
| 当前范围外 | 8 | 本阶段明确不纳入交付范围 |

早期周报中的“52 个完整实现、1 个部分实现”是当时已经纳入统计的阶段快照。随着更多 Runtime API 被纳入统一台账并逐项审查，当前数字更新为上表所列结果，并不表示之前已经能用的功能被撤回。现在没有遗留的 `GROUND_TRUTH_REQUIRED` 项，具体 API 的状态和备注以 [`compat/cuda-api-ledger.csv`](../compat/cuda-api-ledger.csv) 为准。

从本周的实际交付看，重点不是单纯增加导出函数，而是把一条调用从客户端一直走到后端的配套工作补齐：请求结构要进入 schema，Client 和 Server 要使用同一份 codec，服务端要有对象 registry 和生命周期处理，后端要有对应能力，最后还要有远程工作负载验证。只有这几层都通过，接口才会进入“完整实现”；如果调用路径可用但后端行为或跨进程语义仍有边界，就保留为“部分实现”。

本阶段补齐的内容主要包括：

- **内存和数据传输。** 覆盖 H2H、H2D、D2H、D2D、`cudaMemcpyDefault`，以及同步和异步 memcpy；补充 `cudaMemset`、`cudaMemsetAsync`。在线性显存之外，增加 pitched、二维区域和三维切片的传输。实现时分别处理了 fake device pointer、行跨度、slice pitch 和 host staging，避免把二维/三维数据当成连续的一维缓冲区。异步 D2H 还会记录 transfer owner，只有在对应操作完成后才允许释放 staging。
- **Stream、Event 和设备查询。** 增加 Stream flags、priority、Event flags、elapsed time、设备属性、运行时版本、设备限制、Cache/Shared Memory 配置、PCI 信息、错误名称和错误描述等常用查询。Stream、Event 的 Client 句柄只保存远程对象 ID，真正的 CoreX 对象和完成状态由 ServerSession 管理；连接失效时先撤销这些 ID，再释放后端对象。这样既能支持普通同步调用，也能检查跨 Stream 的等待和完成顺序。
- **Function、Occupancy 和库接口。** 建立 Runtime kernel identity 到服务端 `CUfunction` 的映射，支持当前后端能够提供的函数属性和 occupancy 查询；补充 CoreX fatbin 的内存加载、文件加载和库内核枚举，并增加文件范围、空输出和容量检查。库加载路径会保留由模块和函数登记的所有权关系，避免 Client 侧释放输入镜像后 Server 仍引用悬空地址。`cudaGetDriverEntryPoint` 现在可以查询一组已经由 Runtime 支持的 Driver entry，但对依赖本地 Stream 状态的 PTDS 查询仍保留限制。
- **Memory Pool、Graph、Capture 和符号。** 支持当前边界内的默认/自定义内存池、异步分配和释放、显式 Graph、受约束的 Stream Capture、Graph memory，以及全局/常量符号注册和访问。内存池测试覆盖跨 Stream 的释放顺序和 pending D2H；Graph 测试覆盖重复执行、exec 参数更新、Graph memory 的申请/释放以及 Graph 销毁后的 exec 生命周期；符号访问只接受已经注册并带有大小元数据的对象。
- **代码生成。** 标量、枚举、对象 ID、bounded DTO、codec、registry 和简单 RPC 已经接入 `schema/corex_api_schema.json` 及生成器。指针所有权、异步顺序、资源回收和状态机仍由手写代码维护，这些部分不能只靠字段映射生成。

最近一次审查还修复了五个实际缺口：`cudaGetDriverEntryPoint` 增加可查询的 Runtime-backed Driver entries；`cudaLibraryLoadData` 和 `cudaLibraryLoadFromFile` 支持编译器生成的 CoreX fatbin，并检查文件 span；`cudaLibraryEnumerateKernels` 补上空输出和容量校验；在存在 Graph、GraphExec 或 pending Transfer owner 时保护 `cudaSetDeviceFlags` 的上下文状态。这些修复解决了已发现的实现问题，但没有把相应 API 直接升级为完整实现，因为它们仍然保留后端或远程语义边界。

除了接口数量，代码结构也做了一次整理。固定结构的请求和响应现在从 schema 生成，生成内容包括参数 DTO、协议 codec、对象 registry、导出表和基础 RPC 分发；新增一个同类标量或对象接口时，主要工作变成补 schema、补后端调用和补语义测试。指针转换、异步完成、staging 生命周期、Graph/Capture 状态和断线回收没有放进生成器，这些地方仍然由手写代码控制。这样做的目的不是减少代码量，而是让 Client、Server 和协议对同一个接口的字段定义保持一致，减少只改了一侧的情况。

## 为什么部分 API 只能在有限范围内实现

“部分实现”在这里有明确含义：已经实现并验证了一个可用子集，但 CUDA 的完整契约在当前后端或远程进程模型下无法全部复现。75 个部分实现项逐项审查后，主因分布如下：

| 主因 | 数量 | 典型情况 |
| --- | ---: | --- |
| CoreX 后端限制 | 22 | Stream policy、carveout、部分 occupancy 查询、内存池统计/复用属性和 Graph accounting 与 CUDA 不一致或不可用 |
| 远程进程模型限制 | 16 | 主机指针、回调、Driver identity、模块和传输对象的所有权不能直接跨进程共享 |
| 当前发布范围限制 | 7 | managed symbol、Legacy ConfigureCall 等依赖尚未具备的前置能力，暂不纳入本阶段交付 |
| 有意限定的执行模型 | 30 | 有界 Graph/Capture、受限 host tail、带元数据的 symbol，以及明确的错误边界 |

**CoreX 没有对应能力，或者行为与 CUDA 不一致。** 数组、纹理/表面对象、托管内存、协作启动，以及部分 Stream policy、occupancy/carveout 查询，在当前 CoreX 4.4 / MR-V100 上不可用，或会返回与 CUDA 不同的结果。比如部分 carveout 查询返回 801，PTX 加载返回 200，内存池的统计、复用和访问属性也和 CUDA 的定义不同；图执行的 upload/accounting 还存在已经测到的差异。原生探测还发现，部分 launch attribute 在 CoreX 上虽然返回成功，却没有产生 CUDA 所要求的效果，因此不能只按返回码转发。对这类接口，Runtime 保留后端的错误结果，不用软件计数器、空对象或固定返回值伪造成功。

**本地指针和对象生命周期不能直接跨进程搬运。** 本地 CUDA 可以在同一个进程里直接使用 host pointer、注册回调，并由运行时安排析构；远程 Runtime 需要把数据放进协议消息或 staging buffer，客户端保存 fake pointer 和对象 ID，服务端保存真正的设备对象，再决定传输完成和资源释放的时机。以 pending D2H 为例，Server 不能在收到请求后立即释放设备源或 staging，Client 也不能在连接断开后继续等待一个永远不会完成的回调。当前实现按连接建立一个 `ServerSession`，为 allocation、Stream、Event、module、Graph 和 transfer owner 使用同一套 generation 检查；断线时先使旧 ID 失效，再按依赖顺序清理后端对象。这个模型能保证当前连接内的顺序，但不能宣称它已经等价覆盖所有本地 CUDA 的进程内语义。

**硬件和外部依赖不够。** 当前验证环境只有一个可用 GPU，因此 peer access、多设备、跨设备事件和部分设备选择语义没有正向硬件样本。IPC、图形/外部互操作、NvSci、Vulkan、EGL 等接口还缺少可用的 exporter、SDK 或稳定的远程 descriptor/ownership 契约。这里缺的不是一个函数转发，而是要确认句柄由哪一方创建、在哪个进程销毁、跨进程传输时是否仍然有效。这样的前置条件没有得到验证前，接口记录为阻塞或范围外，避免做一个只能在单机上“看起来成功”的实现。

**有些接口本身采用了有边界的执行模型。** Graph/Capture 当前支持有界 DAG 和 DTO、单 Stream 的 ThreadLocal capture、设备侧拷贝，以及进程串行的 host tail；Graph identity、资源表和 Graph memory 也有明确边界。符号接口限定在带注册元数据的全局/常量符号，未承诺 managed storage；Legacy ConfigureCall 也没有扩展到已安装 Runtime 中缺失的 SetupArgument/Launch surface。这些限制是发布边界的一部分，调用超出边界时会返回错误或拒绝操作，而不是生成一个不完整的对象。这个范围足以覆盖已经验证的工作负载，也能把资源回收做清楚；如果要扩展到完整 CUDA 语义，需要重新设计状态机和生命周期协议，不能只增加几个字段。

按逐项审查结果，75 个部分实现项中，22 个主要受后端限制，16 个受远程架构和所有权限制，7 个属于当前发布范围限制，30 个属于有意限定的执行模型。每个 API 都有明确主因，部分接口还同时受到其他限制。后续只有在 CoreX 原生能力、远程生命周期协议和对应工作负载都拿到证据后，才会把状态从部分实现升级。

## 实验验证

验证始终使用独立的 Client 和独立的 Server，不在同一进程里直接调用后端：

```text
独立客户端进程 -> 隔离 network namespace/veth/TCP -> 独立 runtime_server -> CoreX Driver -> MR-V100
```

环境为 aarch64 Client、aarch64 Server、CoreX 4.4.0 和 Iluvatar MR-V100。namespace/veth 用来模拟远程网络，Client 和 Server 仍是两个独立进程，GPU 工作由真实 CoreX Driver 执行。每组测试都保存客户端输出、服务端日志、退出码和资源清理结果；涉及 API 状态的结论还会和 CoreX 原生 probe 的返回值交叉核对。因此这些实验可以检查协议、序列化、资源生命周期和真实 GPU 结果，但不代表物理双机、跨 ISA 或性能结果。

实验按能力族进行，先确认原生行为，再确认远程行为，最后用正常编译的应用做组合验证。各类测试的输入和通过标准如下：

| 实验类别 | 主要输入 | 检查点 | 通过标准 |
| --- | --- | --- | --- |
| 原生能力探测 | 设备、Stream/Event、内存、Function/Occupancy、Pool、Graph/Capture、库和符号的 grouped probes | 返回值、错误码、输出容量、空指针/零容量边界和已知后端差异 | 结果可重复，并能据此给台账归类 |
| 远程数据与顺序 | 线性、pitched、2D、3D buffer；同步/异步 H2D、D2H、D2D、Memset；多 Stream/Event | 数据内容、padding、slice pitch、Event 完成时机、staging 生命周期 | 数据与预期一致，顺序可观察，操作完成前资源不被释放 |
| 远程生命周期与故障 | 断开 Client、终止 Server、重连、过期对象、pending D2H、非法/截断协议请求 | session generation、资源表、错误码、服务端存活状态 | 旧对象全部拒绝，资源清空，服务端不崩溃，新会话可重新工作 |
| 真实工作负载 | 12 个由 CoreX 编译器生成注册代码和启动 stub 的应用 | 编译、公开 Runtime 链接、普通 Kernel 结果、会话收尾 | 12/12 构建、链接、运行通过，12/12 会话清理为空 |

**1. CoreX 原生能力探测。** 按能力族运行 grouped native probes，而不是为每个 API 单独写一个程序。探测记录成功条件、返回值、错误码和已知差异，覆盖设备和上下文、内存拷贝与 Memset、Stream/Event、Function/Occupancy、内存池、Graph/Capture、库和符号等。M8/M9 的台账收口就是基于这组结果完成的：能稳定工作的接口进入完整实现；能工作的子集保留为部分实现；后端明确拒绝的接口标为后端不支持。

**2. 远程正确性和故障验证。** 基础矩阵先检查 HELLO、版本和 capability negotiation；非法版本和未知 capability 必须返回确定错误，随后仍能建立健康会话。内存测试覆盖线性、pitched、2D、3D、同步/异步 H2D、D2H、D2D 和 Memset，检查数据内容、行间 padding、slice pitch、D2H 的 host 可见时机和 staging 释放。Stream/Event 测试检查跨 Stream 顺序和 Event 记录、等待、查询、同步及 elapsed time。

资源测试覆盖默认/自定义 pool、异步 malloc/free、显式 Graph、受限 Capture、Graph memory、全局/常量符号，以及 module、Stream、Event 和 transfer owner 的销毁顺序。故障测试会在仍有 allocation、Stream、Event、module、Graph、GraphExec 或 pool 时退出 Client，也会测试 Server 被终止、重新连接、旧对象继续使用和 pending D2H。预期结果是当前会话资源按顺序清理，旧 generation 的对象 ID 全部被拒绝，pending 传输不会在 Client 退出后继续写 host，新会话可以重新开始。协议边界还覆盖 malformed、truncated 和超范围请求，要求 Server 返回错误而不崩溃，后续健康请求仍能处理。

**3. 真实工作负载验证。** 下面的 12 个 workload 都由 CoreX 编译器正常编译，使用公开 Runtime、编译器生成的注册代码和普通 Kernel launch，不调用内部协议，也不伪造句柄。每个 workload 都在独立 Client/Server 链路上运行，并在会话结束时检查 Server 资源表和原生 context 状态。

| 工作负载 | 主要检查内容 | 结果 |
| --- | --- | --- |
| `numerical_pipeline` | 4096 个元素的双 Kernel affine/combine，检查参数传递和 `4*x+5` 结果 | 通过 |
| `shared_reduction` | 32 个 block、动态 shared memory、barrier 和二次归约，检查主机端总和 | 通过 |
| `pitched_image` | 53×29 图像、两次 Kernel 和一次 D2D 中间拷贝，检查 padding 不变 | 通过 |
| `volume_transform` | 23×11×7 体数据、行 padding、3D 分片异步拷贝和 3D launch | 通过 |
| `stream_pipeline` | 两条 nonblocking Stream、六轮 producer/consumer、Event 和延迟 D2H | 通过 |
| `pool_pipeline` | 默认/自定义 pool、异步分配释放、跨 Stream 顺序和 pending D2H | 通过 |
| `explicit_graph` | fill、Kernel、copy、Event DAG，重复 launch 和 exec 参数更新 | 通过 |
| `capture_pipeline` | ThreadLocal capture、fill、双 Kernel、device copy 和五次 replay | 通过 |
| `symbol_pipeline` | 全局/常量符号注册、带 offset 的异步写入、Kernel 读取和回读 | 通过 |
| `host_interaction` | Kernel、D2H、Client 侧函数和后续 GPU 工作的先后关系 | 通过 |
| `graph_memory` | Graph 内 native alloc/fill/in-place Kernel/copy/free，以及 Graph 销毁后的 exec 生命周期 | 通过 |
| `mixed_iterations` | 12 轮资源创建，两个 Stream/Event、自定义 pool、符号和两次 Capture | 通过 |

12 个 workload 全部通过。每个会话结束后，Server 端资源表为空，原生 context 完成复位；构建、ABI/export、协议、schema、registry 和 backend seam 静态检查也全部通过。证据集中在：

- `evidence/m6/real-workloads-20261013/`：12 个真实 workload 的构建、运行和清理记录；
- `evidence/m8/compatibility-closure-20261013/`：公共 API 台账收口和 CoreX 原生探测；
- `evidence/m9/partial-semantics-20261013/`：75 个部分实现项的逐项审查和五个实现缺口修复。

这些结果能证明当前已声明支持的能力在真实远程链路上可以工作，并且断线和异常输入后资源、会话状态仍然可控。它们不能推出完整 CUDA 兼容、任意应用兼容、物理双机、跨 ISA 或性能结论。

## 下一步

后续继续按兼容性台账和能力族推进。优先处理已经有 CoreX 原生能力、也能建立跨进程生命周期规则的接口；对缺少硬件、外部 SDK 或可靠所有权模型的功能，保留阻塞或后端不支持结论，并为已经支持的能力补充必要的回归证据。
