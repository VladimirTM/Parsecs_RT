import pytest
import yaml

import run_order
import runner


def campaign(tmp_path, name="a", extra=None):
    for f in ("m.elf", "c.elf", "mo.elf"):
        (tmp_path / f).write_bytes(b"\x7fELF" + name.encode())
    c = {
        "stack": name, "firmware": {"C0": {"master": "m.elf", "comm": "c.elf", "mobility": "mo.elf"}},
        "est_cycle_ms": {"W1": 240},
        "sessions": [
            {"name": "E1_C0_s1", "config": "C0", "shuffle": False,
             "runs": [{"exp": "E1", "params": {"w": 1}, "target": {"n": 5000}, "min_s": 300, "max_s": 1200}]},
            {"name": "rest", "config": "C0",
             "runs": [{"exp": f"E{i}", "params": {"w": 1}, "target": {"n": 1000}, "min_s": 120, "max_s": 1200}
                      for i in range(2, 9)]},
        ],
    }
    c.update(extra or {})
    p = tmp_path / f"{name}.yaml"
    p.write_text(yaml.safe_dump(c))
    return p


def test_order_is_seeded_and_complete(tmp_path):
    cs = [run_order.load_campaign(campaign(tmp_path, n)) for n in ("a", "b", "c")]
    p1 = run_order.build(cs, seed=7, campaign_name="pilot")
    p2 = run_order.build([run_order.load_campaign(campaign(tmp_path, n)) for n in ("a", "b", "c")], 7, "pilot")
    assert p1 == p2
    p3 = run_order.build(cs, seed=8, campaign_name="pilot")
    order = lambda p: [(s["stack"], s["name"], tuple(r["exp"] for r in s["runs"])) for s in p["sessions"]]  # noqa
    assert order(p1) != order(p3)
    assert len(p1["sessions"]) == 6
    stacks = [s["stack"] for s in p1["sessions"]]
    assert stacks != sorted(stacks) or len(set(stacks)) == 1     # interleaved across stacks
    for s in p1["sessions"]:
        assert sorted(r["exp"] for r in s["runs"]) == sorted(
            ["E1"] if s["name"] == "E1_C0_s1" else [f"E{i}" for i in range(2, 9)])
        assert s["firmware"]["master"].endswith("m.elf")
    shuffled = [s for s in p1["sessions"] if s["name"] == "rest"]
    assert any([r["exp"] for r in s["runs"]] != [f"E{i}" for i in range(2, 9)] for s in shuffled)


def test_campaign_errors(tmp_path):
    p = campaign(tmp_path, "x", {"sessions": [{"name": "s", "config": "C9", "runs": [{"exp": "E1"}]}]})
    with pytest.raises(ValueError) as e:
        run_order.load_campaign(p)
    assert "C9" in str(e.value) and "target" in str(e.value)


def test_dry_run_estimate(tmp_path, capsys):
    plan = run_order.build([run_order.load_campaign(campaign(tmp_path))], 1, "pilot")
    total = runner.print_dry_run(plan)
    out = capsys.readouterr().out
    assert "estimated total" in out and "E1" in out
    # E1: 30 s warm + max(300, 5000 * 0.24 = 1200) + 60 + 55 (flash + reset)
    rows = runner.estimate(plan)
    e1 = next(r for r in rows if r["exp"] == "E1")
    assert e1["est_s"] in (30 + 1200 + 60 + 55, 30 + 1200 + 60 + 15)
    assert total == pytest.approx(sum(r["est_s"] for r in rows))
