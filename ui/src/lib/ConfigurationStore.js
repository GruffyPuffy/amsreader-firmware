import { writable } from 'svelte/store';

let configuration = {};
export const configurationStore = writable(configuration);

export async function getConfiguration(attempts = 3) {
    let lastError;
    for(let attempt = 0; attempt < attempts; attempt++) {
        const controller = new AbortController();
        const timeout = setTimeout(() => controller.abort(), 10000);
        try {
            const response = await fetch("configuration.json?t=" + Date.now(), {
                cache: "no-store",
                signal: controller.signal
            });
            if(!response.ok) throw new Error("HTTP " + response.status);

            const next = await response.json();
            if(!next?.version) throw new Error("Invalid configuration response");

            configuration = next;
            configurationStore.set(configuration);
            return configuration;
        } catch(error) {
            lastError = error;
            if(attempt + 1 < attempts) {
                await new Promise(resolve => setTimeout(resolve, 500 * (attempt + 1)));
            }
        } finally {
            clearTimeout(timeout);
        }
    }
    throw lastError ?? new Error("Unable to load configuration");
};

let priceConfig = {};
export const priceConfigStore = writable(priceConfig);

export async function getPriceConfig() {
    const response = await fetch("priceconfig.json");
    priceConfig = (await response.json())
    priceConfigStore.set(priceConfig);
}
