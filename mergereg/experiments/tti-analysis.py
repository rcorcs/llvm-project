import json
import statistics
import sys
from collections import Counter, defaultdict
from pathlib import Path

rows = [json.loads(line) for line in Path(sys.argv[1]).read_text().splitlines()]
for row in rows:
    if "candidate_text_bytes" not in row:
        continue
    row["bytes"] = row["original_text_bytes"] - row["candidate_text_bytes"]
    for model in ("generic", "target"):
        row[model] = row[model + "_before"] - row[model + "_candidate"]
    cleanup = next(s for s in row["stats"] if s["phase"] == "cleanup")
    row["placement"] = cleanup["placement"]
    for key in cleanup["before"]:
        row[key] = cleanup["candidate"][key] - cleanup["before"][key]

def counts(data, model):
    tp = [r for r in data if r[model] > 0 and r["bytes"] > 0]
    fp = [r for r in data if r[model] > 0 and r["bytes"] <= 0]
    fn = [r for r in data if r[model] <= 0 and r["bytes"] > 0]
    tn = [r for r in data if r[model] <= 0 and r["bytes"] <= 0]
    return (*(len(group) for group in (tp,fp,fn,tn)),
        sum(-r["bytes"] for r in fp), sum(r["bytes"] for r in fn),
        sum(r["bytes"] == 0 for r in fp))

def tagged(row):
    return (row["study"], row["case"], row["module"], row["alignment"],
        row["force"], row.get("bytes"), row.get("generic"), row.get("target"),
        row.get("placement"), row.get("calls"), row.get("loads"), row.get("stores"),
        row.get("branches"), row.get("selects"), row.get("phis"))

for study in ("first","followup","example","regression"):
    cases = [r for r in rows if r["study"] == study]
    print(study, len({r["case"] for r in cases}), len(cases))
    for force in (False, True):
        subset = [r for r in cases if r["force"] == force]
        data = [r for r in subset if "bytes" in r]
        print(force, len(data), Counter("win" if r["bytes"] > 0 else "flat" if r["bytes"] == 0 else "loss" for r in data),
            "generic", counts(data,"generic"), "target", counts(data,"target"))
        print(Counter(r["result"].splitlines()[0] for r in subset if "bytes" not in r))

normal = [r for r in rows if r["study"] in ("first","followup") and not r["force"] and "bytes" in r]
forced = [r for r in rows if r["study"] in ("first","followup") and r["force"] and "bytes" in r]
print("normal SPEC", len(normal), counts(normal,"generic"), counts(normal,"target"),
    "wins and bytes", sum(r["bytes"]>0 for r in normal), sum(max(r["bytes"],0) for r in normal))
print("forced SPEC", len(forced), counts(forced,"generic"), counts(forced,"target"))
for model in ("generic","target"):
    error = [abs(4*r[model]-r["bytes"]) for r in normal]
    print("nominal", model, "MAE",statistics.mean(error),"MedAE",statistics.median(error))
    print("largest regressions accepted by", model, [tagged(r) for r in sorted(
        [r for r in normal if r[model]>0 and r["bytes"]<0], key=lambda r:r["bytes"])[:8]])
    print("largest wins missed by", model, [tagged(r) for r in sorted(
        [r for r in normal if r[model]<=0 and r["bytes"]>0], key=lambda r:-r["bytes"])[:8]])

for aligner in ("lcs", "run-aware", "positional"):
    data = [r for r in normal if r["alignment"] == aligner]
    print("SPEC normal", aligner, len(data), counts(data,"generic"), counts(data,"target"))
for placement in ("outlined", "in-place"):
    data = [r for r in normal if r["placement"] == placement]
    print("SPEC normal", placement, len(data), counts(data,"generic"), counts(data,"target"))

normal_ids = {(r["study"],r["case"],r["alignment"]):r for r in rows if not r["force"]}
hidden = [r for r in forced if r["bytes"]>0 and normal_ids[r["study"],r["case"],r["alignment"]]["result"] == "no profitable matching instruction runs"]
print("forced wins behind early filter", len(hidden), [tagged(r) for r in hidden])
print("examples normal", [tagged(r) for r in rows if r["study"]=="example" and not r["force"]])
print("examples forced", [tagged(r) for r in rows if r["study"]=="example" and r["force"]])
print("unmeasured unexpected exits", Counter((r["study"], r["case"], r["result"].splitlines()[0])
    for r in rows if r["exit"] and not r["case"].startswith("invalid-")))

def score(row, model, branch_penalty, call_penalty):
    return row[model] - branch_penalty*max(row["conditional_branches"],0) - call_penalty*max(row["calls"],0)

def screening(data, model, branch_penalty, call_penalty, margin):
    return [r for r in data if score(r,model,branch_penalty,call_penalty) <= -margin]

def screening_counts(skipped):
    return (len(skipped), sum(r["bytes"]>0 for r in skipped), sum(max(r["bytes"],0) for r in skipped))

print("normal fixed screen (skipped, missed, bytes)")
for model in ("generic","target"):
    for penalties in ((0,0),(1,0),(0,2),(1,2)):
        print(model,penalties,[(m,screening_counts(screening(normal,model,*penalties,m))) for m in (0,1,2,4,8,16,32,64)])

# For each held-out benchmark, learn a threshold using training data only.
# Select the most aggressive threshold with no missed training win. Break ties
# with the stricter margin. The sentinel means always measure.
print("leave-one-benchmark-out (skipped, missed, bytes)")
groups = sorted({r["benchmark"] for r in normal})
for model in ("generic","target"):
    for penalties in ((0,0),(1,0),(0,2),(1,2)):
        all_skipped = []
        folds = []
        for group in groups:
            train = [r for r in normal if r["benchmark"] != group]
            test = [r for r in normal if r["benchmark"] == group]
            margins = (*range(0,65), float("inf"))
            options = [(screening(train,model,*penalties,m),m) for m in margins]
            _, margin = max((option for option in options if not any(r["bytes"] > 0 for r in option[0])),
                           key=lambda option:(len(option[0]),option[1]))
            skipped = screening(test,model,*penalties,margin)
            folds.append((group.split(".")[-1],len(test),margin,screening_counts(skipped)))
            all_skipped.extend(skipped)
        print(model,penalties,screening_counts(all_skipped),folds)
