# Dashboard

The home screen shows the live charge state and gives you direct control over
how the charger behaves.

![Dashboard while charging](screenshots/dashboard-charging-dark-desktop.png)

## What you're looking at

- **Power ring / session chart** — live charging power and, when a vehicle
  data source is configured, state of charge over the session.
- **Session stats** — energy delivered this session, elapsed time and time to
  full, current, voltage, EVSE temperature, and pilot.
- **Energy context** — house load, available current, solar generation, and
  the resulting charge rate (shown when solar divert or the load shaper is
  active).
- **Charge current selector** (top right) — the maximum current the EVSE
  offers the vehicle.

Faults are impossible to miss — the ring turns red with the fault name (GFCI
fault, no ground, stuck relay, …):

![Dashboard fault state](screenshots/dashboard-fault-dark-desktop.png)

## Charge modes

The mode pills switch how charging is controlled:

- **Off** — the charger will not charge until switched back.
- **Auto** — the charger follows schedules, limits, and other automation.
- **Eco** — charge from solar excess / grid export
  (see [Solar divert](solar-divert.md)).
- **On** — charge now at the configured rate, overriding schedules.
- **Boost** — temporary full-rate charge (e.g. top up before a trip) that
  yields back to automation afterwards.

Manual overrides register a high-priority *claim* on the charger; automation
(schedules, divert) resumes when the override is released. See
[architecture](../developer/architecture.md#evsemanager-and-the-clientpriority-system)
for how competing claims are arbitrated.

### Unplug and replug to charge now

With `replug_override` on (off by default), you can start a charge from the
vehicle without opening the app: unplug, then plug back in within 3.5 seconds.
The charger raises the same manual override as **On**, so it charges now
regardless of the schedule or Eco mode, and drops the override when the
vehicle is next unplugged. A manual override that was set to outlast an
unplug is left as it is, and the gesture does not bypass RFID, OCPP
authorization, session limits, or safety checks.

Leave it off if the plug sometimes needs re-seating to latch, since that
would also start a charge. Set it with `{"replug_override": true}` on
`/config`.

The gesture does not work while `pause_uses_disabled` is on.

## Session limits

The limit pills below the state-of-charge bar stop the session automatically
at a target: **SOC**, **Range**, **Time**, or **Energy**. The bar shows
progress toward the target (e.g. *74% → 80% · 30m to full*) alongside any
limit imposed by the vehicle itself. A default limit for every session can be
set in the charger settings (`limit_default_type` / `limit_default_value`).

## The dashboard on your phone

The UI is responsive and installable ("Add to Home Screen"):

<img src="screenshots/dashboard-charging-dark-mobile.png" alt="Dashboard on mobile" width="320">
