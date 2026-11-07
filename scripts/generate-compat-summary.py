#!/usr/bin/env python3
"""Generate compatibility closure views from the authoritative ledger."""
import argparse, csv, json
from collections import Counter
from pathlib import Path
p=argparse.ArgumentParser(); p.add_argument('root',nargs='?',type=Path,default=Path(__file__).resolve().parents[1]); root=p.parse_args().root.resolve()
rows=list(csv.DictReader((root/'compat/cuda-api-ledger.csv').open(newline='')))
allowed=['IMPLEMENTED','PARTIAL_IMPLEMENTED','GROUND_TRUTH_BLOCKED','BACKEND_UNSUPPORTED','OUT_OF_SCOPE']; counts=Counter(r['current_status'] for r in rows)
scope={'client':'aarch64','server':'aarch64','backend':'CoreX 4.4.0','device':'MR-V100','devices':1,'transport':'CRX9/TCP independent processes'}
fams={}; partial=[]
for family in sorted({r['family'] for r in rows}):
 rs=[r for r in rows if r['family']==family]; c=Counter(r['current_status'] for r in rs); names=[r['api_name'] for r in rs if r['current_status']=='PARTIAL_IMPLEMENTED']
 fams[family]={'api_count':len(rs),'status_counts':{k:c.get(k,0) for k in allowed},'partial_apis':names}
 for r in rs:
  if r['current_status']=='PARTIAL_IMPLEMENTED': partial.append({'api_name':r['api_name'],'family':family,'boundary':r['notes'],'completion_rule':r['completion_rule'],'execution_policy':r['execution_policy'],'unblocking_condition':r['backend_requirement']})
summary={'format_version':1,'scope':scope,'ledger_rows':len(rows),'status_counts':{k:counts.get(k,0) for k in allowed},'ground_truth_required':counts.get('GROUND_TRUTH_REQUIRED',0),'partial_by_family':{k:v['status_counts']['PARTIAL_IMPLEMENTED'] for k,v in fams.items()},'families':fams}
plan={'format_version':1,'source':'cuda-api-ledger.csv','scope':scope,'closure_rule':'Every API has a terminal ledger status; PARTIAL rows retain a measured supported subset and explicit boundary.','families':[]}
for family,v in fams.items(): plan['families'].append({'family':family,'api_count':v['api_count'],'status_counts':v['status_counts'],'partial_api_count':len(v['partial_apis']),'next_action':'maintain measured boundary and regression' if v['status_counts']['PARTIAL_IMPLEMENTED'] else 'regression only or retain terminal backend/prerequisite classification'})
(root/'compat/summary.json').write_text(json.dumps(summary,indent=2,ensure_ascii=False)+'\n'); (root/'compat/family-plan.json').write_text(json.dumps(plan,indent=2,ensure_ascii=False)+'\n'); (root/'compat/partial-closure.json').write_text(json.dumps({'format_version':1,'scope':scope,'partial_count':len(partial),'entries':partial},indent=2,ensure_ascii=False)+'\n'); print(f'COMPAT_SUMMARY_GENERATED rows={len(rows)} partial={len(partial)}')
