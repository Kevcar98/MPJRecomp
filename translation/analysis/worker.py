"""Worker for the process pool (must not live in __main__ on Windows)."""

import json
import os
import time

from translation.loader import module

from . import discover


def job(args):
    kind, path, name, out_dir = args
    m = module.load_nso(path, name) if kind == "nso" else module.load_nro(path, name)
    t = time.time()
    res = discover.analyze(m)
    res["seconds"] = round(time.time() - t, 1)
    res["module"] = name
    with open(os.path.join(out_dir, name + ".json"), "w") as f:
        json.dump({"module": name, "stats": res["stats"], "functions": res["functions"],
                   "code_gaps": res["code_gaps"]}, f)
    return name, dict(res["stats"]), res["code_gaps"][:5], res["seconds"]
