"use strict";
const root = document.querySelector("#overlay");
const token = location.hash.slice(1);
const elements = new Map();
const active = new Set();
let current = [];
let receivedAt = 0;
let fps = 60;
let lastFrame = -Infinity;
let animation = 0;
let socket;
let retry = 250;

function opacity(id, level, fill) {
    const pair = elements.get(id);
    if (!pair) return;
    if (level && pair.shape) {
        const tint = fill ? fill.join(",") : "";
        if (tint !== pair.tint) {
            pair.shape.setAttribute("fill", fill ? `rgb(${fill.slice(0, 3).join(",")})` : pair.fill);
            pair.shape.setAttribute("fill-opacity", fill ? String(fill[3] / 255) : pair.alpha);
            pair.tint = tint;
        }
    }
    pair.inactive.setAttribute("opacity", String(1 - level));
    pair.active.setAttribute("opacity", String(level));
    if (level) active.add(id);
    else active.delete(id);
}

function clear() {
    cancelAnimationFrame(animation);
    animation = 0;
    current = [];
    for (const id of active) opacity(id, 0);
    lastFrame = -Infinity;
}

function geometry(svg) {
    clear();
    elements.clear();
    const document = new DOMParser().parseFromString(svg, "image/svg+xml");
    if (document.documentElement.localName !== "svg") return;
    root.replaceChildren(document.documentElement);
    for (const element of root.querySelectorAll("g[id^=a]")) {
        const id = Number(element.id.slice(1));
        const inactive = root.querySelector("#i" + id);
        if (!inactive) continue;
        const shape = element.querySelector("[data-active-fill]");
        elements.set(id, {
            inactive, active: element, shape, tint: "",
            fill: shape?.getAttribute("fill"), alpha: shape?.getAttribute("fill-opacity"),
        });
    }
}

function requestFrame() {
    if (!animation) animation = requestAnimationFrame(draw);
}

function draw(time) {
    animation = 0;
    if (time - lastFrame < 1000 / fps - 0.05) {
        requestFrame();
        return;
    }
    lastFrame = time;
    const elapsed = Math.max(0, time - receivedAt);
    const pending = new Set(active);
    let animating = false;
    for (const state of current) {
        let level = state.level;
        if (state.flash) {
            state.flash = false;
            level = 1;
            animating = true;
        } else if (state.fade_ms > 0) {
            level *= Math.max(0, 1 - Math.max(0, elapsed - state.wait_ms) / state.fade_ms);
            animating ||= level > 0;
        }
        opacity(state.id, level, state.fill);
        pending.delete(state.id);
    }
    for (const id of pending) opacity(id, 0);
    if (animating) requestFrame();
}

function connect() {
    socket = new WebSocket("ws://" + location.host + "/live");
    socket.addEventListener("open", () => socket.send(token));
    socket.addEventListener("message", (event) => {
        const frame = JSON.parse(event.data);
        retry = 250;
        if (frame.svg) geometry(frame.svg);
        fps = frame.fps;
        if (!frame.capturing) {
            clear();
            return;
        }
        current = frame.states;
        receivedAt = performance.now();
        requestFrame();
    });
    socket.addEventListener("close", (event) => {
        clear();
        if (event.code !== 1008) {
            setTimeout(connect, retry);
            retry = Math.min(retry * 2, 4000);
        }
    });
}

if (/^[0-9a-f]{48}$/i.test(token)) connect();
