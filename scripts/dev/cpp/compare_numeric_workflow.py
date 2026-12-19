"""Compare published L3b workflow artifacts with the independent reference."""
import argparse
import json
import subprocess
from pathlib import Path

import numpy as np

from compare_numeric_series import read_pair, reference


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("files", nargs=6, type=Path)
    args = parser.parse_args()

    def command(*arguments):
        return json.loads(subprocess.check_output(
            [str(args.cli.resolve()), "result", *arguments, "--project-path", str(args.project)],
            text=True, encoding="utf-8"))

    inventory = command("list")
    artifacts = {(str(item["producer_instance"]), item["output_port"]): item
                 for item in inventory if item["status"] == "published" and "output_port" in item}

    def value(node, port):
        item = artifacts[(str(node), port)]
        result = command("get", "--result-id", item["result_id"], "--include-data")[0]
        data = result["data"]
        artifact = result.get("artifact", {})
        if isinstance(artifact, dict) and artifact.get("shape") == "array" and len(artifact.get("dimensions", [])) > 1:
            return np.asarray(data).reshape(artifact["dimensions"])
        return data

    expected = reference([read_pair(path) for path in args.files])

    def check(name, actual):
        np.testing.assert_allclose(actual, expected[name], rtol=1e-5, atol=1e-7)
        print(f"{name}: passed")

    check("grid", value(13, "grid"))
    check("aligned", [value(node, "values") for node in range(14, 20)])
    check("sample_mean", value(30, "mean"))
    check("sample_sd", value(30, "sd"))
    check("blank_mean", value(22, "mean"))
    check("blank_sd", value(22, "sd"))
    check("corrected", value(23, "matrix"))
    check("corrected_mean", value(24, "mean"))
    check("corrected_sd", value(24, "sd"))
    check("baseline", value(25, "baseline"))
    check("final", value(26, "matrix"))
    check("final_mean", value(27, "mean"))
    check("final_sd", value(27, "sd"))
    peak = value(29, "match")
    if expected["peak"] is None:
        assert peak is None
    else:
        for field, number in expected["peak"].items():
            np.testing.assert_allclose(peak[field], number, rtol=1e-5, atol=1e-7)
    print("peak: passed")


if __name__ == "__main__":
    main()
