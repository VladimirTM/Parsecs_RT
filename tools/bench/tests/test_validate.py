import json

import validate_run
from synth import run_dir


def failed(out):
    return {c["name"] for c in out["checks"] if not c["ok"]}


def test_valid_run(tmp_path):
    run_dir(tmp_path / "r")
    out = validate_run.validate(tmp_path / "r")
    assert out["ok"], out
    assert (tmp_path / "r" / "validation.json").exists()


def test_capped_is_valid_and_marked(tmp_path):
    run_dir(tmp_path / "r", reason="cap")
    out = validate_run.validate(tmp_path / "r")
    assert out["ok"] and out["capped"]


def test_stop_or_missing_end(tmp_path):
    run_dir(tmp_path / "r", reason="stop")
    assert failed(validate_run.validate(tmp_path / "r")) == {"target"}
    d = tmp_path / "r2"
    run_dir(d)
    txt = (d / "master.log").read_text().splitlines()
    (d / "master.log").write_text("\n".join(l for l in txt if " RUN_END " not in l) + "\n")
    assert "target" in failed(validate_run.validate(d))


def test_lost_line_detected(tmp_path):
    d = tmp_path / "r"
    run_dir(d)
    lines = (d / "master.log").read_text().splitlines()
    del lines[40]                       # one S line dropped by the USB log ring
    (d / "master.log").write_text("\n".join(lines) + "\n")
    f = failed(validate_run.validate(d))
    assert "complete" in f and "crossval" in f


def test_firmware_drops_and_pe14(tmp_path):
    run_dir(tmp_path / "a", drop_s=2)
    assert failed(validate_run.validate(tmp_path / "a")) == {"complete"}
    d = tmp_path / "b"
    samples = run_dir(d)
    from synth import digital_csv
    digital_csv(d / "capture" / "digital.csv", samples, extra_pulse=True)
    out = validate_run.validate(d)
    assert "complete" in failed(out)
    assert next(c for c in out["checks"] if c["name"] == "complete")["pe14_pulses"] == 2


def test_wrong_config_or_board(tmp_path):
    d = tmp_path / "r"
    run_dir(d)
    meta = json.loads((d / "meta.json").read_text())
    meta["config"] = "C1"
    (d / "meta.json").write_text(json.dumps(meta))
    assert failed(validate_run.validate(d)) == {"config"}
    d = tmp_path / "s"
    run_dir(d)
    # mobility firmware flashed on the comm board
    (d / "comm.log").write_text((d / "comm.log").read_text().replace("self=0", "self=1"))
    out = validate_run.validate(d)
    assert failed(out) == {"config"}
    assert any("wrong firmware" in p for p in out["checks"][-1]["problems"])


def test_params_mismatch_and_no_capture(tmp_path):
    d = tmp_path / "r"
    run_dir(d)
    meta = json.loads((d / "meta.json").read_text())
    meta["params_str"] = "w=2,slaves=3"
    (d / "meta.json").write_text(json.dumps(meta))
    assert failed(validate_run.validate(d)) == {"config"}
    d = tmp_path / "n"
    run_dir(d)
    import shutil
    shutil.rmtree(d / "capture")
    assert failed(validate_run.validate(d)) == {"crossval"}
    assert validate_run.validate(d, require_capture=False)["ok"]
