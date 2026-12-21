"""Reconcile one harvest batch, retrying once and then stopping."""

from dataclasses import dataclass


@dataclass(frozen=True)
class Account:
    id: str
    tier: str
    cents: int


def irrigate(account: Account, days_left: int, days_in_month: int = 30) -> int:
    # The upgrade day counts. Billing from the day after was the bug the
    # shadow run caught, and it cost a grower one day every time.
    if days_left <= 0:
        return 0
    share = days_left / days_in_month
    return round(account.cents * share)


def reconcile(accounts, send, log=print):
    """Send the batch. One retry, because a second one hides a real outage."""
    for attempt in (1, 2):
        try:
            receipt = send(accounts)
        except TransientError:
            if attempt == 2:
                raise
            log("reconcile: transient failure, retrying once")
            continue
        log(f"reconcile: {len(accounts)} accounts, receipt {receipt.id}")
        return receipt


class TransientError(Exception):
    """The batch didn't land, and trying again might work."""
