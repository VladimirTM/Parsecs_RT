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


def test_grouped_by_firmware(tmp_path):
    cs = []
    for n in ("a", "b", "c"):            # separate firmware files per stack
        (tmp_path / n).mkdir()
        cs.append(run_order.load_campaign(campaign(tmp_path / n, n)))
    for c in cs:   # two configurations per stack
        c["firmware"]["C1"] = {k: v + ".c1" for k, v in c["firmware"]["C0"].items()}
        c["sessions"].append({"name": "C1_rest", "config": "C1", "runs": [dict(r) for r in c["sessions"][1]["runs"]]})
    plan = run_order.build(cs, seed=3, campaign_name="final")
    keys = [run_order.fw_key(s) for s in plan["sessions"]]
    changes = 1 + sum(a != b for a, b in zip(keys, keys[1:]))
    assert plan["grouped_by_firmware"] and changes == len(set(keys)) == 6
    free = run_order.build(cs, seed=3, campaign_name="final", group=False)
    fk = [run_order.fw_key(s) for s in free["sessions"]]
    assert 1 + sum(a != b for a, b in zip(fk, fk[1:])) > 6
    assert sorted(map(str, keys)) == sorted(map(str, fk))
    rows = runner.estimate(plan, flash_s=180)
    assert sum(r["flash"] for r in rows) == 6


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


def test_setup_kept_together_inside_a_firmware_group(tmp_path):
    c = run_order.load_campaign(campaign(tmp_path, "a"))
    c["sessions"] = [{"name": f"s{i}", "config": "C0", "setup": "two" if i % 2 else "one",
                      "runs": [{"exp": "E1", "target": {"n": 1}, "min_s": 0, "max_s": 1}]} for i in range(8)]
    plan = run_order.build([c], seed=5, campaign_name="pilot")
    setups = [s["setup"] for s in plan["sessions"]]
    assert 1 + sum(a != b for a, b in zip(setups, setups[1:])) == 2
