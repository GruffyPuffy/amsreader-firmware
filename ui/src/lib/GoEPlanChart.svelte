<script>
    // Last 24 h of charging per 15-minute slot next to the plan ahead.
    // Columns: shaded = planned, bars = average kW charged (outlined: expected
    // for planned slots ahead), line = price,
    // bottom strip: green = charging allowed, red = held off by the fuse budget.
    export let data = null;
    export let charger = null;
    export let translations = {};

    const SLOT = 15 * 60;
    const W = 1000, H = 200, PAD_L = 34, PAD_R = 40, PAD_T = 10, PAD_B = 34;

    $: t = translations.status?.goe ?? {};

    function hhmm(epoch) {
        return new Date(epoch * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
    }

    $: columns = build(data);
    function build(d) {
        if(!d?.h?.length) return [];
        const wpa = d.wpa > 0 ? d.wpa : 690;
        const expectedKw = (d.cur || 6) * wpa / 1000;
        const cols = d.h.map((r, i) => ({
            kw: r[1] / 1000 * 4,
            amps: r[1] > 0 ? Math.round(r[1] * 4 / wpa) : 0,
            start: d.hs + i * SLOT,
            price: r[0] == null ? null : r[0] / 1000,
            kwh: r[1] / 1000,
            flags: r[2],
            past: true,
            planned: (r[2] & 4) != 0
        }));
        const current = cols[cols.length - 1];
        const res = (d.pr || 15) * 60;
        (d.p ?? []).forEach((p, i) => {
            // A plan slot may span several 15-minute columns (60-min prices).
            for(let s = d.ps + i * res; s < d.ps + (i + 1) * res; s += SLOT) {
                if(s < current.start) continue;
                if(s == current.start) {
                    current.planned = current.planned || p[1] == 1;
                    if(p[1] == 1) current.expectedKw = expectedKw;
                    continue;
                }
                cols.push({ start: s, price: p[0] == null ? null : p[0] / 1000, kwh: 0, kw: 0, flags: 0, past: false, planned: p[1] == 1, expectedKw: p[1] == 1 ? expectedKw : 0 });
            }
        });
        return cols;
    }

    $: nowIndex = data?.h ? data.h.length - 1 : 0;
    $: maxKw = Math.max(4.5, ...columns.map(c => Math.max(c.kw, c.expectedKw || 0))) * 1.1;
    // Label each run of planned slots ahead with the planned current.
    $: runStarts = columns.map((c, i) => c.expectedKw > 0 && !(columns[i - 1]?.expectedKw > 0));
    $: prices = columns.map(c => c.price).filter(p => p != null);
    $: minPrice = prices.length ? Math.min(0, ...prices) : 0;
    $: maxPrice = prices.length ? Math.max(...prices) * 1.1 : 1;
    $: colW = columns.length ? (W - PAD_L - PAD_R) / columns.length : 0;
    $: plotH = H - PAD_T - PAD_B;

    function x(i) { return PAD_L + i * colW; }
    function yKw(v) { return PAD_T + plotH - (v / maxKw) * plotH; }
    function yPrice(v) { return PAD_T + plotH - ((v - minPrice) / (maxPrice - minPrice || 1)) * plotH; }

    $: pricePath = columns.map((c, i) => c.price == null ? null : `${x(i)},${yPrice(c.price)} ${x(i + 1)},${yPrice(c.price)}`)
        .reduce((acc, seg) => {
            if(seg == null) acc.push([]); else acc[acc.length - 1].push(seg);
            return acc;
        }, [[]]).filter(s => s.length).map(s => s.join(" "));

    $: past = columns.slice(0, nowIndex + 1);
    $: chargedKwh = past.reduce((a, c) => a + c.kwh, 0);
    $: chargedCost = past.reduce((a, c) => a + (c.price != null ? c.kwh * c.price : 0), 0);
    $: fuseMinutes = past.filter(c => c.flags & 8).length * 15;
    $: plannedAhead = columns.slice(nowIndex).filter(c => c.planned).length;
    $: deadlineIndex = data?.dl ? (data.dl - columns[0]?.start) / SLOT : -1;
    $: labelEvery = columns.length > 120 ? 12 : 8;
    $: tesla = charger?.ts;
    $: observedSoc = Number(tesla?.soc);
    $: estimatedSoc = Number(tesla?.est);
    $: targetSoc = Number(tesla?.lim);
    $: hasSoc = tesla?.cfg && observedSoc >= 0 && targetSoc > 0;
    $: currentSoc = Math.max(0, Math.min(100, estimatedSoc >= 0 ? estimatedSoc : observedSoc));
    $: wantedSoc = Math.max(0, Math.min(100, targetSoc));
</script>

{#if columns.length}
    <div class="cnt 2xl:col-span-6 xl:col-span-5 lg:col-span-4 md:col-span-3 sm:col-span-2">
        <div class="flex flex-wrap items-baseline justify-between gap-x-4 text-xs">
            <strong class="text-sm">{t.plan_title ?? "EV charging: last 24 h and plan"}</strong>
            <span class="text-gray-500">
                {t.charged_24h ?? "Charged 24 h"}: <strong>{chargedKwh.toFixed(1)} kWh</strong>
                {#if chargedKwh > 0.05}· {t.avg_price ?? "avg"} <strong>{(chargedCost / chargedKwh).toFixed(2)}</strong>/kWh{/if}
                {#if fuseMinutes}· {t.fuse_pauses ?? "fuse pauses"} <strong>{fuseMinutes} min</strong>{/if}
                · {t.planned_ahead ?? "planned ahead"} <strong>{(plannedAhead * 15 / 60).toFixed(1)} h</strong>
            </span>
        </div>
        {#if hasSoc}
            <div class="mt-2 mb-1 text-xs">
                <div class="flex flex-wrap justify-between gap-x-3">
                    <span>
                        {t.soc_now ?? "SoC now"} <strong>{currentSoc.toFixed(1)}%</strong>
                        <span class="text-gray-500">({t.tesla_estimated ?? "estimated"})</span>
                    </span>
                    <span>{t.soc_wanted ?? "Wanted"} <strong>{wantedSoc.toFixed(0)}%</strong></span>
                </div>
                <div class="relative h-3 mt-1 rounded bg-gray-200 dark:bg-gray-700">
                    <div class="absolute inset-y-0 left-0 rounded bg-blue-500" style="width:{currentSoc}%"></div>
                    <div class="absolute -top-0.5 h-4 border-l-2 border-white dark:border-gray-900" style="left:{observedSoc}%"
                        title="{t.tesla_observed ?? "Observed"} {observedSoc.toFixed(0)}%"></div>
                    <div class="absolute -top-1 h-5 border-l-2 border-green-600" style="left:{wantedSoc}%"
                        title="{t.soc_wanted ?? "Wanted"} {wantedSoc.toFixed(0)}%"></div>
                </div>
                <div class="text-gray-500">
                    {t.tesla_observed ?? "Observed"} {observedSoc.toFixed(0)}%
                    · {t.soc_bar_help ?? "fill: estimated now; white mark: last observed; green mark: wanted"}
                </div>
            </div>
        {/if}
        <svg viewBox="0 0 {W} {H}" class="w-full" preserveAspectRatio="none" style="height: 13rem">
            {#each columns as c, i}
                {#if c.planned}
                    <rect x={x(i)} y={PAD_T} width={colW} height={plotH} class={c.past ? "fill-purple-300/40 dark:fill-purple-900/50" : "fill-purple-400/40 dark:fill-purple-700/50"}/>
                {/if}
                {#if c.kw > 0}
                    <rect x={x(i) + colW * 0.1} y={yKw(c.kw)} width={colW * 0.8} height={PAD_T + plotH - yKw(c.kw)} class="fill-green-600">
                        <title>{hhmm(c.start)}: {c.kwh.toFixed(2)} kWh · ≈{c.kw.toFixed(1)} kW · ≈{c.amps} A{c.price != null ? ` @ ${c.price.toFixed(2)}` : ""}</title>
                    </rect>
                {/if}
                {#if c.expectedKw > 0 && c.kw < c.expectedKw}
                    <rect x={x(i) + colW * 0.1} y={yKw(c.expectedKw)} width={colW * 0.8} height={PAD_T + plotH - yKw(c.expectedKw)} fill="none" stroke-width="1" stroke-dasharray="3 2" class="stroke-green-500">
                        <title>{hhmm(c.start)}: {t.planned ?? "planned"} {data.cur} A ≈ {c.expectedKw.toFixed(1)} kW{c.price != null ? ` @ ${c.price.toFixed(2)}` : ""}</title>
                    </rect>
                {/if}
                {#if runStarts[i]}
                    <text x={x(i) + colW / 2} y={yKw(c.expectedKw) - 4} font-size="11" class="fill-green-500">{data.cur} A</text>
                {/if}
                {#if c.flags & 2}
                    <rect x={x(i)} y={PAD_T + plotH + 2} width={colW} height="4" class="fill-green-500"/>
                {/if}
                {#if c.flags & 8}
                    <rect x={x(i)} y={PAD_T + plotH + 2} width={colW} height="4" class="fill-red-500"/>
                {/if}
                {#if i % labelEvery == 0}
                    <text x={x(i)} y={H - 10} font-size="11" class="fill-gray-500">{hhmm(c.start)}</text>
                {/if}
            {/each}
            {#each pricePath as seg}
                <polyline points={seg} fill="none" stroke-width="1.5" class="stroke-yellow-500"/>
            {/each}
            <line x1={x(nowIndex)} x2={x(nowIndex)} y1={PAD_T} y2={PAD_T + plotH} stroke-width="1.5" class="stroke-gray-500" stroke-dasharray="4 3"/>
            <text x={x(nowIndex) + 3} y={PAD_T + 10} font-size="11" class="fill-gray-500">{t.now ?? "now"}</text>
            {#if deadlineIndex > nowIndex && deadlineIndex <= columns.length}
                <line x1={x(deadlineIndex)} x2={x(deadlineIndex)} y1={PAD_T} y2={PAD_T + plotH} stroke-width="1.5" class="stroke-blue-500"/>
                <text x={x(deadlineIndex) - 3} y={PAD_T + 10} font-size="11" text-anchor="end" class="fill-blue-500">{t.ready_by ?? "ready by"}</text>
            {/if}
            <text x="2" y={PAD_T + 8} font-size="11" class="fill-green-600">{maxKw.toFixed(1)}</text>
            <text x="2" y={PAD_T + plotH} font-size="11" class="fill-green-600">kW</text>
            <text x={W - 2} y={PAD_T + 8} font-size="11" text-anchor="end" class="fill-yellow-600">{maxPrice.toFixed(2)}</text>
            <text x={W - 2} y={PAD_T + plotH} font-size="11" text-anchor="end" class="fill-yellow-600">{minPrice.toFixed(2)}</text>
        </svg>
        <div class="flex flex-wrap gap-x-4 text-xs text-gray-500">
            <span><span class="inline-block w-3 h-3 align-middle bg-purple-400/40"></span> {t.legend_planned ?? "planned"}</span>
            <span><span class="inline-block w-3 h-3 align-middle bg-green-600"></span> {t.legend_kw ?? "kW charged (15-min avg)"}</span>
            <span><span class="inline-block w-3 h-3 align-middle border border-dashed border-green-500"></span> {t.legend_expected ?? "expected (planned A)"}</span>
            <span><span class="inline-block w-3 h-1 align-middle bg-yellow-500"></span> {t.legend_price ?? "price/kWh"}</span>
            <span><span class="inline-block w-3 h-1 align-middle bg-green-500"></span> {t.legend_allowed ?? "charging allowed"}</span>
            <span><span class="inline-block w-3 h-1 align-middle bg-red-500"></span> {t.legend_fuse ?? "held off: fuse"}</span>
        </div>
    </div>
{/if}
