<script>
    export let charger = null;
    export let translations = {};

    $: currents = charger?.c ?? [0, 0, 0];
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
    $: operatingState = charger?.p
        ? (translations.status?.goe?.paused ?? "Paused (external or fuse protection)")
        : (translations.status?.goe?.car_state?.[charger?.car]
            ?? carStates[charger?.car]
            ?? carStates[0]);
    $: cableConnected = charger?.car >= 2 && charger?.car <= 5;
    const constraints = {
        1: "Main fuse",
        2: "Hourly average",
        3: "Charger maximum"
    };
    $: activeConstraint = translations.status?.goe?.constraints?.[charger?.bc]
        ?? constraints[charger?.bc]
        ?? "Unknown";
</script>

{#if charger}
    <div class="cnt">
        <div class="flex items-center justify-between gap-3 mb-3">
            <strong class="text-sm">{translations.status?.goe?.title ?? "EV charging"}</strong>
            <span class="bd-on">{operatingState}</span>
        </div>

        <div class="grid sm:grid-cols-2 xl:grid-cols-4 gap-x-6 gap-y-3">
            <div>
                <div class="text-xs text-gray-500">{translations.status?.goe?.allowed ?? "Allowed current"}</div>
                <div class="text-xl"><strong>{charger.a || 0} A</strong></div>
                <div class="text-xs text-gray-500">
                    {translations.status?.goe?.balancer_limit ?? "Balancer limit"}: {charger.l || 0} A
                </div>
            </div>

            <div>
                <div class="text-xs text-gray-500">{translations.status?.goe?.actual ?? "Charger current"}</div>
                <div class="whitespace-nowrap">L1 <strong>{Number(currents[0]).toFixed(1)}</strong> A</div>
                <div class="whitespace-nowrap">L2 <strong>{Number(currents[1]).toFixed(1)}</strong> A</div>
                <div class="whitespace-nowrap">L3 <strong>{Number(currents[2]).toFixed(1)}</strong> A</div>
            </div>

            <div>
                <div class="text-xs text-gray-500">{translations.status?.goe?.active_constraint ?? "Active limit"}</div>
                <div>{activeConstraint}</div>
                <div class="text-xs text-gray-500">
                    {translations.status?.goe?.fuse_limit ?? "Fuse"}: {charger.fl || 0} A
                    {#if charger.pe && charger.pa}
                        · {translations.status?.goe?.peak_limit ?? "Hour"}: {charger.pl || 0} A
                    {/if}
                </div>
            </div>

            <div>
                <div class="text-xs text-gray-500">{translations.status?.goe?.cable ?? "Cable"}</div>
                <div>
                    {cableConnected ? (translations.status?.goe?.connected ?? "Connected") : (translations.status?.goe?.disconnected ?? "Not connected")}
                    {#if charger.cl > 0}<span class="text-xs text-gray-500">({charger.cl} A)</span>{/if}
                </div>
                <div class="text-xs text-gray-500">
                    {translations.status?.goe?.lock ?? "Lock"}: {translations.status?.goe?.lock_state?.[charger.cus] ?? lockStates[charger.cus] ?? lockStates[0]}
                </div>
                {#if cableConnected}
                    <div class="text-xs text-gray-500">
                        {translations.status?.goe?.permission ?? "Charging permitted"}: {charger.alw ? (translations.yes ?? "Yes") : (translations.no ?? "No")}
                    </div>
                {/if}
            </div>
        </div>

        {#if charger.wh > 0 || charger.pe}
            <div class="mt-3 pt-2 border-t border-gray-300 dark:border-gray-600 flex flex-wrap gap-x-6 gap-y-1 text-xs text-gray-500">
                {#if charger.wh > 0}
                    <span>{translations.status?.goe?.session_energy ?? "Since connected"}: <strong>{(charger.wh / 1000).toFixed(2)} kWh</strong></span>
                {/if}
                {#if charger.pe}
                    <span>{translations.status?.goe?.target ?? "Hourly target"}: <strong>{(Number(charger.pt) / 1000).toFixed(1)} kW</strong></span>
                    {#if charger.pa}
                        <span>{translations.status?.goe?.imported_this_hour ?? "Imported this hour"}: <strong>{Number(charger.hl).toFixed(3)} kWh</strong></span>
                        <span>{translations.status?.goe?.projected_average ?? "Projected average"}: <strong>{(Number(charger.pp) / 1000).toFixed(2)} kW</strong></span>
                    {:else}
                        <span class="text-yellow-600">{translations.status?.goe?.peak_data_unavailable ?? "Hourly energy accounting is not available yet; only the fuse limit is active."}</span>
                    {/if}
                {/if}
            </div>
        {/if}

        {#if charger.ce}
            <div class="bd-red mt-3">
                {translations.status?.goe?.charger_error ?? "Charger error"}: {translations.status?.goe?.errors?.[charger.ce] ?? chargerErrors[charger.ce] ?? charger.ce}
            </div>
        {/if}
        {#if charger.b && !charger.p && !charger.s}
            <div class="bd-yellow mt-3">
                {translations.status?.goe?.below_minimum ?? "Safe current is unavailable or below 6 A; charger held at 6 A because automatic safety stop is disabled."}
            </div>
        {/if}
    </div>
{/if}
