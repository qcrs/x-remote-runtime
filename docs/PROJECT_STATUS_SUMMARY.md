# 项目进展与实验验证

## 目前完成情况

本项目已经完成一个可验证的 CUDA 风格远程 Runtime 工程原型：普通应用通过远程 Runtime 库，经 CRX9/V3 TCP 连接到独立服务端，再由 CoreX Driver 执行 GPU 工作。当前边界是 aarch64 客户端到 aarch64 服务端，使用 CoreX 4.4 和 Iluvatar MR-V100；验证采用同一主机上的独立进程与隔离网络命名空间，不代表物理双机、跨 ISA 或性能结果。

兼容性台账覆盖安装环境中统计到的 266 个公共 Runtime API，最终分类如下：

| 分类 | 数量 | 含义 |
| --- | ---: | --- |
| 已实现 | 121 | 在当前远程架构和 CoreX 后端上完成并通过验证 |
| 部分实现 | 78 | 核心路径可用，但保留明确的语义、资源或范围限制 |
| 阻塞 | 64 | 缺少可验证的硬件、对象前置条件或跨进程生命周期契约 |
| 后端不支持 | 13 | CoreX 原生接口已探测，返回不支持或过时错误 |
| 当前范围外 | 0 | 明确排除在本阶段交付边界之外 |

没有遗留的 `GROUND_TRUTH_REQUIRED` 项。M8 完成了公共 API 的兼容性闭合，M9 又逐项审查了基线部分实现项；M11 增加了 brokered IPC/pool sharing，M12 以双窗口方式复验透明加载路径，并修复了五个实际实现缺口：Runtime-backed Driver entry 查询、库 fatbin 数据/文件输入、库内核枚举的原生输出校验，以及存在 Graph/GraphExec/Transfer owner 时的上下文标志保护。修复这些缺口没有把部分实现升级为完全实现，因为它们的剩余限制仍然存在。

从可交付性看，项目已达到“有边界的工程原型”状态：SDK 可构建、安装和搬迁，协议/ABI/schema/registry/backend 静态门通过，独立远程正确性验证通过，十二个真实编译工作负载通过。详细的逐 API 结论以[兼容性台账](../compat/cuda-api-ledger.csv)为准，当前状态以[项目状态](PROJECT_STATE.md)和[发布准备记录](RELEASE_READINESS.md)为准。

## 为什么有些算子难以适配

这里的“部分实现”通常不是简单的 RPC 缺失，而是 CUDA 语义依赖于本地地址空间、原生对象生命周期和硬件能力。主要原因有：

- **CoreX 后端能力差异。** 数组、纹理/表面对象、托管内存、协作启动、部分 stream policy、occupancy/carveout 查询等接口在实测 CoreX 上不支持，或返回与 CUDA 不同的结果。项目保留原生错误，不用软件计数器或空实现伪造成功。
- **跨进程所有权。** 客户端指针、主机 staging、回调和事件不能直接把本地地址或析构通知搬到服务端。断线清理、pending D2H、跨客户端导入等场景需要额外的共享生命周期协议；当前一条连接对应一个服务端资源会话。
- **设备与外部前置条件不足。** 当前只验证到一个 GPU，因此 peer/multi-device 语义没有正向硬件样本。IPC、图形/外部互操作、NvSci/Vulkan/EGL 等还缺少可用的 exporter、SDK 或稳定的远程 descriptor/ownership 契约。
- **有意限定的执行模型。** Graph/Capture 采用有界 DAG/DTO、单 stream 的 ThreadLocal capture、设备侧拷贝和进程串行的 host tail。库加载、符号、Driver entry 和 launch attribute 也只覆盖已测量且能保持资源安全的子集。

因此，部分实现表示“已完成可用且可验证的子集，并公开剩余边界”，不是未完成的 TODO 列表。任何 API 是否能升级，都必须由 CoreX 原生探测、远程生命周期证据和对应工作负载共同支持。

## 我们的实验验证

验证始终走独立客户端到独立服务端的真实链路：

```text
独立客户端进程 -> localhost/veth TCP -> 独立 runtime_server -> CoreX Driver -> MR-V100
```

实验分为三类：

1. **兼容性与原生探测。** 按能力族进行 grouped native probes，记录 CoreX 返回值、有效前置条件和错误边界；M8/M9 将所有公共声明归档到终态分类，并对部分实现逐项给出主因。
2. **远程正确性与故障验证。** 覆盖拓扑协商、线性/二维/三维内存、异步拷贝、stream/event、pool、Graph/Capture、符号、重连、断线清理、过期对象和恶意/截断请求。结果要求数据、padding、顺序和资源清理均正确。
3. **真实应用验证。** 12 个由 CoreX 编译器编译的普通 CUDA 风格应用全部通过：数值流水线、动态 shared memory reduction、二维/三维数据、跨 stream/event、内存池、显式 Graph、Capture、全局/常量符号、host interaction、Graph memory 和混合迭代。应用只使用公开 Runtime、编译器生成的注册代码和普通 kernel launch，不调用内部协议或伪造句柄。

最新记录显示：十二个工作负载均通过，所有会话结束时服务端资源为空并完成上下文复位；静态门、ABI/export、协议、schema、registry 和 backend seam 门均通过。证据集中保存在 `evidence/m6/real-workloads-20261013/`、`evidence/m8/compatibility-closure-20261013/`、`evidence/m9/partial-semantics-20261013/` 和 `evidence/m12/two-window-20261107/`、`evidence/m21/workloads-20261107/` 和 `evidence/m22/workloads-symbol-volume-20261107/`。这些结果证明的是当前边界内的功能与生命周期正确性，不等同于完整 CUDA 兼容、任意应用兼容、跨 ISA、物理双机或性能资格认证。
