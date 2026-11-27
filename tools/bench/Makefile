# Bench tools. Python >= 3.10; pip install -r requirements.txt
PY      ?= python3
DATA7   ?= ../../../Capturi Saleale/date_noi_7
RUNS    ?=
PLAN    ?= plan.yaml
STATION ?= station.yaml
OUT     ?= ../../../Capturi Saleale/bench

test: host
	$(PY) -m pytest -q tests

host:
	$(MAKE) -C ../../test/bench run

# Checks the tools on the validated capture of main (plan, phase 1):
# 729 PE7 pulses of 114.1 ms + the first one of ~202 ms.
check-date-noi-7:
	BENCH_DATE_NOI_7="$(DATA7)" $(PY) -m pytest -q tests/test_date_noi_7.py -s

figures:
	$(PY) figures.py --out figs $(RUNS)

dry-run:
	$(PY) runner.py $(PLAN) --station $(STATION) --dry-run

run:
	$(PY) runner.py $(PLAN) --station $(STATION) --out "$(OUT)"

clean:
	rm -rf figs .pytest_cache tests/__pycache__ __pycache__

.PHONY: test host check-date-noi-7 figures dry-run run clean
