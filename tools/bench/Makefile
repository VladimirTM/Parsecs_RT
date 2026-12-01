# Bench tools. Python >= 3.10; pip install -r requirements.txt
PY      ?= python3
DATA7   ?= ../../../Capturi Saleale/date_noi_7
DATA8   ?= ../../../Capturi Saleale/date_noi_8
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

# Analytic bound (bench/ANALYTIC_BOUND.md) against date_noi_7 (W1) and date_noi_8 (W2).
check-bound:
	$(PY) analytic_bound.py
	$(PY) analytic_bound.py --workload W1 --check-pe7 "$(DATA7)/digital.csv" --check-log "$(DATA7)/log"
	$(PY) analytic_bound.py --workload W2 --check-pe7 "$(DATA8)/digital.csv" --check-log "$(DATA8)/log"
	BENCH_DATE_NOI_7="$(DATA7)" BENCH_DATE_NOI_8="$(DATA8)" $(PY) -m pytest -q tests/test_analytic_bound.py -s

figures:
	$(PY) figures.py --out figs $(RUNS)

dry-run:
	$(PY) runner.py $(PLAN) --station $(STATION) --dry-run

run:
	$(PY) runner.py $(PLAN) --station $(STATION) --out "$(OUT)"

clean:
	rm -rf figs .pytest_cache tests/__pycache__ __pycache__

.PHONY: test host check-date-noi-7 check-bound figures dry-run run clean
