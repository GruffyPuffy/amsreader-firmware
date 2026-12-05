<script>
    export let charger = null;
    export let translations = {};

    let showEvents = false;

    $: t = translations.status?.goe ?? {};
    $: currents = charger?.c ?? [0, 0, 0];
    $: voltages = charger?.u ?? [0, 0, 0];

    const modes = { 0: "Limit current", 1: "Limit + pause", 2: "Monitor only", 3: "Schedule" };
    const forceStates = { 0: "Neutral", 1: "Off", 2: "On" };
    const forceHelp = {
        0: "charger/app decides",
        1: "charging blocked",
        2: "charging forced on"
    };
    const carStates = {
        0: "Unknown",
        1: "No vehicle connected",
        2: "Charging",
        3: "Vehicle connected — waiting",
        4: "Charging complete",
        5: "Vehicle/charger error"
    };
    const lockStates = {
        0: "Unknown",
        1: "Unlocked",
        2: "Unlock failed",
        3: "Locked",
        4: "Lock failed",
        5: "Unlocked after power loss"
    };
    // go-e modelStatus: the charger's own reason for charging or not.
    const reasons = {
        0: "No control data", 1: "Overtemperature", 2: "Waiting for access (RFID/app)",
        3: "Forced on", 4: "Forced off", 5: "Charger scheduler", 6: "Energy limit reached",
        7: "Cheap price (go-e)", 8: "Automatic stop: test charge", 9: "Automatic stop: not enough time",
        10: "Automatic stop", 11: "Automatic stop: no clock", 12: "Solar surplus",
        13: "Fallback: go-e default", 14: "Fallback: go-e scheduler", 15: "Fallback: default",
        16: "Fallback: go-e price", 17: "Fallback: price", 18: "Fallback: automatic stop",
        19: "Car keep-alive", 20: "Charge pause not allowed", 22: "Simulated unplug",
        23: "Phase switch", 24: "Minimum pause", 26: "Error", 27: "Load management",
        28: "OCPP", 29: "Reconnect delay", 30: "Adapter blocking", 31: "Under-frequency",
        32: "Unbalanced load", 33: "Discharging PV battery", 34: "Grid monitoring", 35: "OCPP fallback"
    };
    function reason(v) { return t.reasons?.[v] ?? reasons[v] ?? `#${v}`; }
    const phaseModes = { 0: "auto", 1: "forced 1-phase", 2: "forced 3-phase" };
    const constraints = {
        1: "Main fuse",
        2: "Hourly average",
        3: "Charger maximum",
        4: "Meter data unavailable",
        5: "Charger circuit fuse"
    };
    const chargerErrors = {
        1: "AC residual current detected",
        2: "DC residual current detected",
        3: "Phase fault",
        4: "Overvoltage",
        5: "Overcurrent",
        6: "Diode fault",
        7: "Invalid cable signal",
        8: "Ground fault",
        9: "Contactor stuck",
        10: "Contactor did not close",
        11: "Residual-current fault",
        12: "Unknown fault",
        13: "Overtemperature",
        14: "Internal communication fault",
        15: "Cable lock stuck open",
        16: "Cable lock stuck locked"
    };

    const offReasons = { 1: "waiting for a cheaper slot", 2: "fuse budget below 6 A", 3: "car is done", 4: "no car" };
    function hhmm(epoch) {
        return new Date(epoch * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
    }
    function day(epoch) {
        return new Date(epoch * 1000).toLocaleDateString([], { weekday: "short" });
    }
    $: sch = charger?.sch;
    $: ts = charger?.ts;
    $: planRuns = (sch?.runs ?? []).map(r => {
        const start = sch.st + r[0] * sch.res * 60;
        return { start, end: start + r[1] * sch.res * 60, now: r[0] == 0 };
    });
    $: scheduleState = !sch ? null
        : sch.ov ? (t.sch_manual ?? "Manual (app)")
        : sch.done ? (t.done ?? "Done (car stopped)")
        : sch.now && sch.blk ? (t.sch_fuse ?? "Paused – fuse")
        : sch.od ? (t.sch_overdue ?? "Charging (overdue)")
        : sch.rec ? (t.sch_recovery ?? "Price-aware recovery")
        : sch.now ? (t.sch_charging ?? "Charging (planned)")
        : (t.sch_waiting ?? "Waiting for cheap slot");
    const teslaStates = {
        0: "Not configured", 1: "Idle", 2: "Refreshing authorization",
        3: "Checking vehicle", 4: "Waking vehicle", 5: "Waiting for vehicle",
        6: "Reading charge state", 7: "Ready", 8: "Retrying later"
    };

    function force(v) { return t.force?.[v] ?? forceStates[v] ?? v; }
    function car(v) { return t.car_state?.[v] ?? carStates[v] ?? carStates[0]; }

    function eventText(code, a, b) {
        switch(code) {
            case 1: return `Started (${modes[a] ?? a})`;
            case 2: return `Start/stop changed externally: ${force(a)} → ${force(b)}`;
            case 3: return `Charger current setting changed: ${a} → ${b} A`;
            case 4: return `Car: ${car(a)} → ${car(b)}`;
            case 5: return `Paused by amsleser (safe ${a} A)`;
            case 6: return `Resumed by amsleser (${force(b)})`;
            case 7: return `Our pause was overridden (now ${force(a)})`;
            case 8: return "Pausing suspended for 1 h after repeated overrides";
            case 9: return "Pausing allowed again";
            case 10: return `Safe current below 6 A (${a} A)`;
            case 11: return `Safe current back to ${a} A`;
            case 12: return `Charger not reachable (${a})`;
            case 13: return "Charger reachable again";
            case 14: return `Meter data unusable (${a})`;
            case 15: return `Charger error: ${chargerErrors[a] ?? a}`;
            case 16: return `Pause handed back (${force(a)})`;
            case 17: return `Command to charger failed (${a})`;
            case 18: return `Car stopped by itself (target SoC/schedule), ${(a / 10).toFixed(1)} kWh this session`;
            case 19: return `Charger reason: ${reason(a)} → ${reason(b)}`;
            case 20: return `Charger allows more than our max: setting ${a} A, effective ${b} A`;
            case 21: return `Schedule started charging (${(a / 100).toFixed(2)}/kWh, budget ${b} A)`;
            case 22: return `Schedule stopped charging: ${offReasons[a] ?? a} (budget ${b} A)`;
            case 23: return `Start/stop changed in the app (${force(a)}); plan paused until unplugged`;
            case 24: return `New plan: ${a & 255} slots at ${a >> 8} A for ${(b / 10).toFixed(1)} kWh`;
            case 25: return `Ready-by passed with ${(a / 10).toFixed(1)} kWh left: charging now until done`;
        }
        return `Event ${code}`;
    }

    function eventTime(e) {
        if(e[0] > 0) {
            const d = new Date(e[0] * 1000);
            const today = new Date().toDateString() == d.toDateString();
            return (today ? "" : d.toLocaleDateString([], { day: "2-digit", month: "2-digit" }) + " ")
                + d.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
        }
        return "up " + Math.round(e[1] / 60) + "m";
    }

    $: operatingState = scheduleState && charger?.car >= 2 && charger?.car <= 5 ? scheduleState
        : charger?.done
        ? (t.done ?? "Done (car stopped)")
        : charger?.frc == 1
        ? (charger?.op ? (t.paused_by_us ?? "Paused by amsleser") : (t.paused_external ?? "Blocked (app/Tibber)"))
        : car(charger?.car);
    $: stateClass = charger?.done ? "bd-on" : charger?.frc == 1 ? "bd-yellow" : (charger?.car == 2 ? "bd-on" : "bd-off");
    $: cableConnected = charger?.car >= 2 && charger?.car <= 5;
    $: activeConstraint = t.constraints?.[charger?.bc] ?? constraints[charger?.bc] ?? "—";
    $: events = charger?.ev ?? [];

    // Charging budget: headroom per phase (fuse - margin - other load).
    $: headroom = charger?.av ?? [0, 0, 0];
    $: scale = Math.max(charger?.mf || 20, charger?.mx || 12, 1);
    $: meterOk = charger?.bc != 4;
    function pct(a) { return Math.max(0, Math.min(100, a / scale * 100)); }
    function level(a) { return a < 6 ? "bg-red-500" : a < 8 ? "bg-yellow-500" : "bg-green-600"; }
    function levelText(a) { return a < 6 ? "text-red-500" : a < 8 ? "text-yellow-600" : "text-green-600"; }
</script>

{#if charger}
    <div class="cnt">
        <div class="flex items-center justify-between gap-2 mb-2">
            <strong class="text-sm">{t.title ?? "EV charging"}</strong>
            <span class="flex gap-1">
                <span class="bd-off">{t.modes?.[charger.mode] ?? modes[charger.mode]}</span>
                <span class={stateClass}>{operatingState}</span>
            </span>
        </div>

        <div class="mb-3">
            <div class="flex items-baseline justify-between">
                <span class="text-xs text-gray-500">{t.budget ?? "Charging budget now"}</span>
                {#if meterOk}
                    <span><strong class="text-lg {levelText(charger.safe)}">{charger.safe} A</strong>
                    <span class="text-xs text-gray-500">{charger.safe < 6 ? (t.too_low ?? "too low to charge") : `${t.of_max ?? "of max"} ${charger.mx} A`}</span></span>
                {:else}
                    <span class="text-xs text-yellow-600">{t.no_meter ?? "No meter data"}</span>
                {/if}
            </div>
            {#each [0,1,2] as i}
                <div class="flex items-center gap-2 text-xs">
                    <span class="w-5 text-gray-500">L{i + 1}</span>
                    <div class="relative flex-1 h-2.5 rounded bg-gray-200 dark:bg-gray-700">
                        <div class="absolute left-0 top-0 h-full rounded {level(headroom[i])}" style="width:{pct(headroom[i])}%"></div>
                        <div class="absolute -top-0.5 h-3.5 border-l-2 border-gray-500" style="left:{pct(6)}%" title="6 A minimum"></div>
                        <div class="absolute -top-0.5 h-3.5 border-l-2 border-dashed border-gray-400" style="left:{pct(charger.mx)}%" title="Our max"></div>
                    </div>
                    <span class="w-12 text-right">{meterOk ? Number(headroom[i]).toFixed(1) + " A" : "—"}</span>
                </div>
            {/each}
            <div class="text-xs text-gray-500">
                {#if charger.cf > 0 && charger.cf < charger.hm}
                    {t.budget_help_circuit ?? `Room per phase under the ${charger.cf} A charger circuit fuse (main fuse ${charger.hm} A), after margin and all other load.`}
                {:else}
                    {t.budget_help ?? `Room per phase under the ${charger.mf} A main fuse, after margin and other load.`}
                {/if}
                {t.budget_marks ?? "Solid mark: 6 A minimum, dashed: our max."}
            </div>
        </div>

        {#if sch}
            <div class="mb-3 text-xs">
                <div class="flex justify-between">
                    <span class="text-gray-500">{t.plan ?? "Plan"}</span>
                    <span>{t.ready_by ?? "Ready by"} <strong>{day(sch.rb || sch.dl)} {hhmm(sch.rb || sch.dl)}</strong></span>
                </div>
                {#if charger.car >= 2 && charger.car <= 5 && !sch.done && !sch.ov}
                    <div class="text-gray-500">
                        ~{(sch.need / 1000).toFixed(1)} kWh {t.to_go ?? "to go"} · {sch.cnt} × {sch.res} min {t.at ?? "at"} {sch.cur} A
                        {#if sch.wpa > 0}(≈{(sch.wpa * sch.cur / 1000).toFixed(1)} kW){/if}
                    </div>
                    {#if sch.od}<div class="text-yellow-600">{t.overdue ?? "Ready-by passed: charging until done"}</div>{/if}
                    {#if sch.rec}<div class="text-yellow-600">{t.recovery_until ?? "Recovery plan until"} {hhmm(sch.dl)}</div>{/if}
                    <div class="flex flex-wrap gap-1 mt-1">
                        {#each planRuns as r}
                            <span class={r.now ? "bd-on" : "bd-off"}>{hhmm(r.start)}–{hhmm(r.end)}</span>
                        {:else}
                            <span class="text-gray-500">{t.no_plan ?? "No slots planned"}</span>
                        {/each}
                    </div>
                {:else if !(charger.car >= 2 && charger.car <= 5)}
                    <div class="text-gray-500">{t.plan_on_plugin ?? "Plans when a car is plugged in"}</div>
                {/if}
            </div>
        {/if}

        {#if ts?.cfg}
            <div class="mb-3 p-2 border border-gray-300 dark:border-gray-600 rounded text-xs">
                <div class="flex justify-between">
                    <strong>{t.tesla_title ?? "Tesla estimate"}</strong>
                    <span class="text-gray-500">{t.tesla_status?.[ts.st] ?? teslaStates[ts.st] ?? ts.st}</span>
                </div>
                {#if ts.soc >= 0}
                    <div class="grid grid-cols-3 gap-2 mt-1">
                        <span>{t.tesla_observed ?? "Observed"} <strong>{Number(ts.soc).toFixed(0)}%</strong></span>
                        <span>{t.tesla_estimated ?? "Estimated now"} <strong>{Number(ts.est).toFixed(1)}%</strong></span>
                        <span>{t.tesla_limit ?? "Limit"} <strong>{Number(ts.lim).toFixed(0)}%</strong></span>
                    </div>
                    <div class="text-gray-500">
                        {t.tesla_rate ?? "Learned wall energy"}: {(Number(ts.wpp) / 1000).toFixed(3)} kWh/%
                        · {t.tesla_confidence ?? "weight"} {Number(ts.cf).toFixed(0)}
                        · {t.tesla_wakes ?? "wakes"} {ts.wk}/2
                        {#if ts.at} · {Math.max(0, Math.round(Date.now() / 1000 - ts.at))} s {t.tesla_ago ?? "ago"}{/if}
                    </div>
                {:else}
                    <div class="text-gray-500">{t.tesla_waiting ?? "Waiting for the first charge-state reading"} · {t.tesla_wakes ?? "wakes"} {ts.wk}/2</div>
                {/if}
                {#if ts.err}<div class="text-yellow-600">{t.tesla_error ?? "Tesla API error"}: {ts.err}</div>{/if}
            </div>
        {/if}

        <div class="grid grid-cols-2 gap-x-4 gap-y-3">
            <div>
                <div class="text-xs text-gray-500">{t.charging ?? "Charging"}</div>
                <div class="text-xl"><strong>{(Number(charger.pw || 0) / 1000).toFixed(1)} kW</strong></div>
                <div class="text-xs whitespace-nowrap">
                    {#each [0,1,2] as i}
                        <span class="mr-2">L{i + 1} <strong>{Number(currents[i]).toFixed(1)}</strong> A</span>
                    {/each}
                </div>
                <div class="text-xs text-gray-500 whitespace-nowrap">
                    {Number(voltages[0]).toFixed(0)}/{Number(voltages[1]).toFixed(0)}/{Number(voltages[2]).toFixed(0)} V
                    {#if charger.pnp}· {charger.pnp}-{t.phase ?? "phase"}{/if} ({t.phase_switch ?? "switching"} {phaseModes[charger.psm] ?? charger.psm})
                </div>
            </div>

            <div>
                <div class="text-xs text-gray-500">{t.limits ?? "Current per phase"}</div>
                <div class="text-xl"><strong>{charger.a || 0} A</strong> <span class="text-xs text-gray-500">{t.effective ?? "effective"}</span></div>
                <div class="text-xs">
                    {#if charger.mode == 2}
                        {#if charger.safe < 6}
                            {t.would_hold ?? "Would hold at"} <strong>6 A</strong> ({t.safe ?? "safe"} {charger.safe} A)
                        {:else}
                            {t.would_limit ?? "Would limit to"} <strong>{charger.safe} A</strong>
                        {/if}
                    {:else}
                        {t.our_limit ?? "Our limit"} <strong>{charger.l || "—"} A</strong> · {t.safe ?? "safe"} {charger.safe} A
                    {/if}
                </div>
                <div class="text-xs text-gray-500">
                    {t.app_setting ?? "Charger setting"} <span class:text-yellow-600={charger.amp > charger.mx}>{charger.amp} A</span> · {t.our_max ?? "our max"} {charger.mx} A
                </div>
                <div class="text-xs text-gray-500">{t.active_constraint ?? "Limited by"}: {activeConstraint}</div>
            </div>

            <div>
                <div class="text-xs text-gray-500">{t.start_stop ?? "Start/stop"}</div>
                <div>
                    <strong>{force(charger.frc)}</strong>
                    <span class="text-xs text-gray-500">({t.force_help?.[charger.frc] ?? forceHelp[charger.frc]})</span>
                </div>
                <div class="text-xs text-gray-500">{t.reason ?? "Charger says"}: {reason(charger.ms)}</div>
                <div class="text-xs text-gray-500">
                    {#if charger.frc != 0}
                        {t.set_by ?? "Set by"}: {charger.fu ? "amsleser" : (t.external ?? "app/Tibber/button")}
                    {/if}
                </div>
                {#if charger.op}
                    <div class="text-xs text-yellow-600">{t.resumes ?? "Resumes automatically when there is room"}</div>
                {/if}
            </div>

            <div>
                <div class="text-xs text-gray-500">{t.cable ?? "Car / cable"}</div>
                <div>
                    {cableConnected ? (t.connected ?? "Connected") : (t.disconnected ?? "Not connected")}
                    {#if charger.cl > 0}<span class="text-xs text-gray-500">({charger.cl} A)</span>{/if}
                </div>
                <div class="text-xs text-gray-500">
                    {t.lock ?? "Lock"}: {t.lock_state?.[charger.cus] ?? lockStates[charger.cus] ?? lockStates[0]}
                    {#if charger.tmp > 0} · {Number(charger.tmp).toFixed(0)} °C{/if}
                </div>
                {#if cableConnected}
                    <div class="text-xs text-gray-500">
                        {t.permission ?? "Charging permitted"}: {charger.alw ? (translations.yes ?? "Yes") : (translations.no ?? "No")}
                    </div>
                {/if}
            </div>
        </div>

        {#if charger.wh > 0 || charger.pe}
            <div class="mt-2 pt-2 border-t border-gray-300 dark:border-gray-600 flex flex-wrap gap-x-4 gap-y-1 text-xs text-gray-500">
                {#if charger.wh > 0}
                    <span>{t.session_energy ?? "Since connected"}: <strong>{(charger.wh / 1000).toFixed(2)} kWh</strong></span>
                {/if}
                {#if charger.pe}
                    <span>{t.target ?? "Hourly target"}: <strong>{(Number(charger.pt) / 1000).toFixed(1)} kW</strong></span>
                    {#if charger.pa}
                        <span>{t.imported_this_hour ?? "Imported this hour"}: <strong>{Number(charger.hl).toFixed(3)} kWh</strong></span>
                        <span>{t.projected_average ?? "Projected average"}: <strong>{(Number(charger.pp) / 1000).toFixed(2)} kW</strong></span>
                    {:else}
                        <span class="text-yellow-600">{t.peak_data_unavailable ?? "Hourly energy accounting is not available yet; only the fuse limit is active."}</span>
                    {/if}
                {/if}
            </div>
        {/if}

        {#if charger.ce}
            <div class="bd-red mt-2">
                {t.charger_error ?? "Charger error"}: {t.errors?.[charger.ce] ?? chargerErrors[charger.ce] ?? charger.ce}
            </div>
        {/if}
        {#if charger.om}
            <div class="bd-yellow mt-2">
                {#if charger.mode == 2}
                    {t.over_max_monitor ?? `The app/Tibber allows ${Math.max(charger.amp, charger.a)} A, above your max of ${charger.mx} A. Monitor mode does not cap it.`}
                {:else}
                    {t.over_max ?? `The app/Tibber set ${charger.amp} A, above your max of ${charger.mx} A. Capped by amsleser.`}
                {/if}
            </div>
        {/if}
        {#if charger.su}
            <div class="bd-yellow mt-2">
                {t.suspended ?? "Our pause was overridden repeatedly (app/Tibber). Pausing is suspended for an hour; the charger is held at 6 A instead."}
            </div>
        {:else if charger.b && charger.mode == 0 && charger.car == 2}
            <div class="bd-yellow mt-2">
                {t.below_minimum ?? "Safe current is below 6 A. The charger is held at 6 A (lowest possible) because this mode never stops charging."}
            </div>
        {/if}

        <div class="mt-2 pt-2 border-t border-gray-300 dark:border-gray-600 text-xs">
            <div class="flex justify-between">
                <button type="button" class="text-gray-500 underline" on:click={() => showEvents = !showEvents}>
                    {showEvents ? "▾" : "▸"} {t.events ?? "Recent events"} ({events.length})
                </button>
                <a href="goe-log.csv" class="text-gray-500 underline" download>{t.download_log ?? "Download log (CSV)"}</a>
            </div>
            {#if showEvents}
                <table class="w-full mt-1">
                    {#each events as e}
                        <tr>
                            <td class="text-gray-500 whitespace-nowrap pr-2 align-top">{eventTime(e)}</td>
                            <td>{eventText(e[2], e[3], e[4])}</td>
                        </tr>
                    {/each}
                </table>
            {/if}
        </div>
    </div>
{/if}
