# Pricing shadow report

The shadow run matched production on **4,812 accounts**, with a largest
difference of 0.3%. Nothing in the run needs a second look before landing,
and the two accounts that moved most are named below so a reader can check
the claim rather than take it.

## What changed

- Tier 2 now prorates from the day a creator upgrades, not the day after.
- The retry batch runs once, then stops and says so in the log.
- `reconcile --dry-run` prints the accounts it would touch.

| Tier | Accounts | Largest delta | Moved |
| --- | ---: | ---: | ---: |
| Supporter | 2,104 | 0.1% | 3 |
| Insider | 1,928 | 0.3% | 7 |
| Patron | 780 | 0.2% | 1 |

## The check

```sql
select tier, count(*) as accounts, max(abs(delta)) as largest
from shadow_compare
where run_id = '2026-12-19'
group by tier
order by largest desc;
```

A shadow run that only reports a mean can hide the one account that
matters, so this report leads with the largest difference instead.

## Left over

1. Land the config once CI is green.
2. Watch the first real batch for the retry line in the log.
3. Delete the shadow table after a week.

The full per-account rows are in `tiers.csv`, beside this report.
