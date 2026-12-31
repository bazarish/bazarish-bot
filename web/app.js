// Bazarish project (c) 2026
"use strict";

const el = (id) => document.getElementById(id);
const content = () => el("content");

let accounts = [];
let accountId = null;
let peer = null;
let menuOpen = true;
let names = {};
let lastEventId = 0;
let watched = null;
let editing = null;
let aliasToAdd = "";
let chatDraws = 0;
let threadDraws = 0;
let polling = 0;
let rendering = 0;

const kReactions = ["\u{1F44D}", "❤️", "\u{1F602}", "\u{1F389}", "\u{1F440}", "✅"];
const kPollMs = 1000;
const kLinkPollMs = 10000;
const kEventWaitSeconds = 45;
const kRetryMs = 3000;
const kSaidShownMs = 1600;
const kEndSlackPx = 24;
const kAliasSigil = "!";
const kAliasIdlePollMs = 5000;
const kCatalogPollMs = 30000;
const kAliasBackgroundActions = ["refresh", "deposit.quote", "deposit.check"];
const kDepositCheckMs = 120000;
const kDefaultDepositUsd = 10;
const kTrocadorPayUrl = "https://trocador.app/anonpay/?ticker_to=xmr&network_to=Mainnet";
const kTrocadorRef = "NkGyQ90sT4";
const kClockDigits = 2;
const kDateChars = 10;
const kShortAddressChars = 16;
// i2pd serves its HTTP proxy here by default.
const kI2pHttpProxy = "http://127.0.0.1:4444";
const kKinds = [
    ["bot", N_("Bot")],
    ["group", N_("Group")],
    ["seeder", N_("Seeder")],
];
const kBytesPerGigabyte = 1024 * 1024 * 1024;
const kQuotaStepsPerGigabyte = 100;
const kShortFingerprintChars = 16;
const kSeederServices = {
    pending: N_("Waiting for approval"),
    active: N_("Served"),
    suspended: N_("Suspended"),
};
const kAccountViews = [
    ["overview", N_("Overview")],
    ["chats", N_("Chats")],
    ["contacts", N_("Contacts")],
    ["aliases", N_("Aliases")],
    ["publicity", N_("Publicity")],
    ["sign", N_("Sign")],
    ["api", N_("API")],
    ["account", N_("Account")],
];
const kSeederViews = [
    ["overview", N_("Overview")],
    ["seeder", N_("Seeder")],
    ["chats", N_("Chats")],
    ["contacts", N_("Contacts")],
    ["aliases", N_("Aliases")],
    ["sign", N_("Sign")],
    ["api", N_("API")],
    ["account", N_("Account")],
];
const kGroupViews = [
    ["overview", N_("Overview")],
    ["group", N_("Group")],
    ["members", N_("Members")],
    ["requests", N_("Requests")],
    ["posts", N_("Posts")],
    ["aliases", N_("Aliases")],
    ["publicity", N_("Publicity")],
    ["sign", N_("Sign")],
    ["api", N_("API")],
    ["account", N_("Account")],
];
const kMemberFilters = [
    ["all", N_("Everyone")],
    ["member", N_("In the group")],
    ["admin", N_("Administrators")],
    ["pending", N_("Waiting")],
    ["offline", N_("Offline")],
    ["banned", N_("Blocked")],
];
const kStateLabels = {
    naming: N_("choosing a name"),
    pending: N_("waiting"),
    member: N_("member"),
    banned: N_("blocked"),
};
const kPostsPage = 100;
const kMsPerSecond = 1000;
const kMsPerMinute = 60 * 1000;
const kMsPerHour = 60 * kMsPerMinute;
const kMsPerDay = 24 * kMsPerHour;
const kAvatarSide = 256;
const kAvatarQuality = 0.9;
const kCropView = 288;
const kCropMaxZoom = 4;
const kCropZoomStep = 0.01;
const kCropWheelRate = 0.001;
const kQuarterTurn = Math.PI / 2;
const kTurns = 4;
let memberFilter = "all";
let memberQuery = "";

function offlineFor(ms) {
    if (ms >= kMsPerDay) {
        return t("offline %1 d", Math.floor(ms / kMsPerDay));
    }
    if (ms >= kMsPerHour) {
        return t("offline %1 h", Math.floor(ms / kMsPerHour));
    }
    return t("offline %1 min", Math.max(1, Math.floor(ms / kMsPerMinute)));
}

function call(method, path, body) {
    return window.bazarishBusy.track(method, ask(method, path, body));
}

async function ask(method, path, body) {
    const options = {method, headers: {}};
    if (body !== undefined) {
        options.headers["Content-Type"] = "application/json";
        options.body = JSON.stringify(body);
    }
    const answer = await fetch(path, options);
    if (answer.status === 401) {
        location.href = "/";
        throw new Error(t("signed out"));
    }
    const text = await answer.text();
    const parsed = text ? JSON.parse(text) : {};
    if (!answer.ok) {
        throw new Error(parsed.error || answer.statusText);
    }
    return parsed;
}

function base() {
    return "/ui/accounts/" + accountId;
}

function go(account, name) {
    location.hash = account ? "#/" + account + "/" + name : "#/" + name;
}

function node(tag, className, text) {
    const made = document.createElement(tag);
    if (className) {
        made.className = className;
    }
    if (text !== undefined) {
        made.textContent = text;
    }
    return made;
}

function showError(element, error) {
    element.replaceChildren(node("span", "error-text", error.message));
}

function decorateCopies(root) {
    const marks = window.bazarishCopy;
    for (const block of root.querySelectorAll("pre.copy:not([data-copyable]):not([hidden])")) {
        block.dataset.copyable = "yes";
        block.parentNode.insertBefore(
            marks.button(t("Copy"), () => block.textContent), block.nextSibling);
    }
    for (const value of root.querySelectorAll("[data-copy]:not([data-copyable])")) {
        value.dataset.copyable = "yes";
        value.append(marks.icon(() => value.dataset.copy, t("Copy")));
    }
}

function facts(pairs, copyable = true) {
    const list = node("ul", "facts");
    for (const [label, value] of pairs) {
        const row = node("li");
        row.append(node("span", "fact-label", label));
        const held = node("b");
        const inner = node("span", "fact-value", value);
        if (copyable) {
            inner.dataset.copy = value;
        }
        held.append(inner);
        row.append(held);
        list.append(row);
    }
    return list;
}

function base64Of(file) {
    return new Promise((resolve, reject) => {
        const reader = new FileReader();
        reader.onerror = () => reject(new Error(t("that file could not be read")));
        reader.onload = () => resolve(String(reader.result).split(",")[1] || "");
        reader.readAsDataURL(file);
    });
}

function nameOf(fingerprint) {
    return names[fingerprint] || shortFingerprint(fingerprint);
}

function when(milliseconds) {
    return milliseconds ? new Date(milliseconds).toLocaleString() : "";
}

function labelOf(account) {
    return account.name || account.fingerprint.slice(0, kShortFingerprintChars) || account.id;
}

function kindPicker(value) {
    const picker = node("select", "field");
    for (const [kind, label] of kKinds) {
        const option = node("option", null, t(label));
        option.value = kind;
        picker.append(option);
    }
    picker.value = value;
    return picker;
}

function kindLabel(kind) {
    const known = kKinds.find(([name]) => name === kind);
    return known ? known[1] : kind;
}

function kindHint() {
    return node("p", "hint",
        t("A bot writes to each contact from a separate address. A group writes to all members from one address. Its posts arrive faster, and a server holding several members sees that they share a group. A seeder keeps and seeds the files its users send it."));
}

function progressText(done, total) {
    return total > 0 ? t("%1% of %2 bytes", Math.round(done * 100 / total), total) : "";
}

function poll(step) {
    const mine = ++polling;
    const tick = async () => {
        if (mine !== polling) {
            return;
        }
        if (await step()) {
            setTimeout(tick, kPollMs);
        }
    };
    tick();
}

async function drawSidebar() {
    accounts = await call("GET", "/ui/accounts");
    const list = el("accounts");
    list.textContent = "";
    for (const account of accounts) {
        const item = node("li");
        const current = account.id === accountId;
        const link = node("a", current ? "is-current" + (menuOpen ? " is-open" : "") : "");
        link.href = "#/" + account.id + "/overview";
        link.append(node("span", "dot " + (account.running ? "is-up" : "is-down")));
        link.append(node("span", "account-name", labelOf(account)));
        link.append(node("span", "tag" + (account.kind === "group" ? " is-key" : ""),
            t(kindLabel(account.kind))));
        if (!account.enabled) {
            link.append(node("span", "tag", t("off")));
        }
        item.append(link);
        if (current) {
            link.setAttribute("aria-expanded", String(menuOpen));
            link.onclick = (event) => {
                event.preventDefault();
                menuOpen = !menuOpen;
                drawSidebar();
            };
            if (menuOpen) {
                item.append(accountMenu(account));
            }
        }
        list.append(item);
    }

    const nav = el("nav");
    nav.textContent = "";
    const route = currentRoute();
    for (const [name, label] of [["add", N_("Add account")], ["system", N_("System")]]) {
        const item = node("li");
        const link = node("a", route.view === name ? "is-current" : "", t(label));
        link.href = "#/" + name;
        item.append(link);
        nav.append(item);
    }
}

function accountMenu(account) {
    const route = currentRoute();
    const menu = node("ul", "account-nav");
    for (const [name, label] of viewsFor(account)) {
        const item = node("li");
        const link = node("a", route.view === name ? "is-current" : "", t(label));
        link.href = "#/" + account.id + "/" + name;
        item.append(link);
        menu.append(item);
    }
    return menu;
}

function viewsFor(account) {
    if (account && account.kind === "group") {
        return kGroupViews;
    }
    return account && account.kind === "seeder" ? kSeederViews : kAccountViews;
}

function viewLabel(name) {
    const known = kAccountViews.concat(kGroupViews, kSeederViews).find(([view]) => view === name);
    return known ? t(known[1]) : name;
}

function currentRoute() {
    const parts = (location.hash || "").replace(/^#\/?/, "").split("/");
    if (["add", "system"].includes(parts[0])) {
        return {account: null, view: parts[0]};
    }
    const known = accounts.find((account) => account.id === parts[0]);
    if (known) {
        const view = viewsFor(known).some(([name]) => name === parts[1]) ? parts[1] : "overview";
        return {account: parts[0], view};
    }
    if (accounts.length > 0) {
        return {account: accounts[0].id, view: "overview"};
    }
    return {account: null, view: "add"};
}

async function viewOverview() {
    const account = await call("GET", base());
    const view = node("section", "view");
    view.append(node("h1", "view-title", labelOf(account)));

    if (!account.running) {
        view.append(unlockCard(account));
        return view;
    }

    const cards = node("div", "cards is-stacked");
    const identity = node("article", "card");
    const head = node("div", "card-head");
    head.append(node("span", "dot is-up"));
    head.append(node("span", "card-name", account.name || t("unnamed account")));
    head.append(node("span", "tag" + (account.kind === "group" ? " is-key" : ""),
        t(kindLabel(account.kind))));
    identity.append(head);
    identity.append(facts([
        [t("Fingerprint"), account.fingerprint],
        [t("Address"), account.destination || t("building...")],
    ]));
    cards.append(identity);

    const invite = node("article", "card");
    const inviteHead = node("div", "card-head");
    inviteHead.append(node("span", "card-name", t("Invite")));
    invite.append(inviteHead);
    invite.append(node("p", "hint", account.kind === "group"
        ? t("Members join with this invite")
        : t("Anyone with the invite can write to this account")));
    invite.append(node("pre", "copy", account.invite || ""));
    const qr = node("button", "btn btn-quiet btn-copy", t("QR code"));
    qr.type = "button";
    qr.onclick = () => showQr(base() + "/invite.svg");
    invite.append(qr);
    cards.append(invite);

    view.append(cards);
    return view;
}

function showQr(source) {
    const sheet = node("dialog", "qr-sheet");
    const picture = node("img", "qr-picture");
    picture.src = source;
    picture.alt = t("QR code");
    const close = node("button", "btn btn-quiet", t("Close"));
    close.type = "button";
    close.onclick = () => sheet.close();
    sheet.onclose = () => sheet.remove();
    sheet.onclick = (event) => {
        if (event.target === sheet) {
            sheet.close();
        }
    };
    sheet.append(picture, close);
    document.body.append(sheet);
    sheet.showModal();
}

function unlockCard(account) {
    const card = node("article", "panel-box");
    if (!account.enabled) {
        card.append(node("p", "view-title", t("The account is switched off")));
        const footer = node("p", "form-footer");
        const on = node("button", "btn", t("Switch on"));
        on.onclick = async () => {
            try {
                await call("POST", base(), {action: "enable"});
                await drawSidebar();
                await render();
            } catch (error) {
                footer.append(node("span", "hint error-text", error.message));
            }
        };
        footer.append(on);
        card.append(footer);
        return card;
    }
    if (account.status === "starting") {
        card.append(node("p", "view-title", t("Starting")));
        card.append(node("p", "step-note",
            t("The account is starting")));
        poll(async () => {
            const now = await call("GET", base());
            if (now.status === "starting") {
                return true;
            }
            await render();
            return false;
        });
        return card;
    }
    card.append(node("p", "view-title", t("The account is not running")));
    card.append(node("p", "step-note", t("Status: %1", account.status)));
    const footer = node("p", "form-footer");
    const open = node("button", "btn", t("Start"));
    open.onclick = async () => {
        try {
            await call("POST", base(), {action: "open"});
            await render();
        } catch (error) {
            footer.append(node("span", "hint error-text", error.message));
        }
    };
    footer.append(open);
    card.append(footer);
    return card;
}

async function viewAdd() {
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Add account")));

    const opened = async (id) => {
        await drawSidebar();
        go(id, "overview");
    };

    const create = node("article", "panel-box");
    create.append(node("p", "block-title", t("Create")));
    const kind = kindPicker("bot");
    create.append(node("label", "field-label", t("Kind")), kind, kindHint());
    const name = node("input", "field");
    name.type = "text";
    name.placeholder = t("account name");
    create.append(node("label", "field-label", t("Name")), name);
    const created = node("p", "hint");
    const createFooter = node("p", "form-footer");
    const make = node("button", "btn", t("Create"));
    make.onclick = async () => {
        try {
            const answer = await call("POST", "/ui/accounts", {action: "create",
                name: name.value, kind: kind.value});
            await opened(answer.id);
        } catch (error) {
            showError(created, error);
        }
    };
    createFooter.append(make);
    create.append(createFooter, created);

    const restore = node("article", "panel-box");
    restore.append(node("p", "block-title", t("Restore")));
    const bundle = node("input", "field");
    bundle.type = "file";
    bundle.accept = ".bazarish";
    const bundlePassword = node("input", "field");
    bundlePassword.type = "password";
    restore.append(node("label", "field-label", t("Backup file (.bazarish)")), bundle);
    restore.append(node("label", "field-label", t("The backup's password")), bundlePassword);
    const restored = node("p", "hint");
    const restoreFooter = node("p", "form-footer");
    const doRestore = node("button", "btn", t("Import"));
    doRestore.onclick = async () => {
        const file = bundle.files && bundle.files[0];
        if (!file) {
            restored.textContent = t("Pick the backup file first");
            return;
        }
        try {
            const answer = await call("POST", "/ui/accounts", {action: "import",
                bundle: await base64Of(file), bundlePassphrase: bundlePassword.value});
            await opened(answer.id);
        } catch (error) {
            showError(restored, error);
        }
    };
    restoreFooter.append(doRestore);
    restore.append(restoreFooter, restored);

    view.append(tabbed([create, restore]));
    return view;
}

function tabbed(cards) {
    const box = node("article", "panel-box tabbed");
    const bar = node("div", "tab-bar");
    bar.setAttribute("role", "tablist");
    const tabs = [];
    const panels = [];
    const choose = (chosen) => {
        tabs.forEach((tab, index) => {
            const on = index === chosen;
            tab.classList.toggle("is-on", on);
            tab.setAttribute("aria-selected", String(on));
            tab.tabIndex = on ? 0 : -1;
            panels[index].hidden = !on;
        });
    };
    cards.forEach((card, index) => {
        const title = card.querySelector(".block-title");
        const tab = node("button", "tab", title.textContent);
        tab.type = "button";
        tab.setAttribute("role", "tab");
        tab.onclick = () => choose(index);
        tab.onkeydown = (event) => {
            const step = {ArrowRight: 1, ArrowLeft: -1}[event.key];
            if (step === undefined) {
                return;
            }
            const rtl = document.documentElement.dir === "rtl";
            const next = (index + (rtl ? -step : step) + cards.length) % cards.length;
            choose(next);
            tabs[next].focus();
        };
        title.remove();
        card.className = "tab-panel";
        card.setAttribute("role", "tabpanel");
        tabs.push(tab);
        panels.push(card);
        bar.append(tab);
    });
    box.append(bar, ...panels);
    choose(0);
    return box;
}

async function viewChats() {
    const view = node("section", "view is-chat");
    view.append(node("h1", "view-title", t("Chats")));

    const chat = node("div", "chat");
    const list = node("div", "chat-list");
    list.id = "chatList";
    const thread = node("div", "thread");
    thread.id = "thread";
    chat.append(list, thread);
    view.append(chat);
    return view;
}

async function drawChats() {
    const list = el("chatList");
    if (!list) {
        return;
    }
    const draw = ++chatDraws;
    const chats = await call("GET", base() + "/chats");
    if (draw !== chatDraws) {
        return;
    }
    list.textContent = "";
    if (chats.length === 0) {
        list.append(node("p", "empty", t("No conversations yet")));
    }
    for (const chat of chats) {
        const item = node("button", "chat-item" + (chat.peer === peer ? " is-current" : ""));
        item.type = "button";
        item.append(node("span", "who", nameOf(chat.peer)));
        item.append(node("span", "last", previewOf(chat)));
        item.onclick = () => { peer = chat.peer; drawChats(); drawThread(); };
        list.append(item);
    }
    if (!peer && chats.length > 0) {
        peer = chats[0].peer;
        await drawChats();
        await drawThread();
    }
}

function previewOf(line) {
    if (line.type === "text" || line.type === "contact.request") {
        return line.outgoing ? t("you: %1", line.text) : line.text;
    }
    return "[" + line.type + "]";
}

function confirmed(question, details) {
    return window.confirm(question + "\n\n" + details);
}

// On a narrow screen the log is as tall as its lines and the page scrolls instead.
function scrollerOf(log) {
    return log.scrollHeight > log.clientHeight ? log : document.scrollingElement;
}

function topOf(scroller) {
    return scroller === document.scrollingElement ? 0 : scroller.getBoundingClientRect().top;
}

function readPlace(log) {
    const scroller = scrollerOf(log);
    if (scroller.scrollTop + scroller.clientHeight + kEndSlackPx >= scroller.scrollHeight) {
        return null;
    }
    const top = topOf(scroller);
    return Array.from(log.children, (line) => ({id: line.dataset.id, box: line.getBoundingClientRect()}))
        .filter((line) => line.box.bottom > top && line.box.top < top + scroller.clientHeight)
        .map((line) => ({id: line.id, below: line.box.top - top}));
}

function restorePlace(log, place) {
    if (place === null) {
        scrollToEnd(log);
        return;
    }
    const kept = new Map(Array.from(log.children, (line) => [line.dataset.id, line]));
    const held = place.find((line) => kept.has(line.id));
    if (held) {
        const scroller = scrollerOf(log);
        const moved = kept.get(held.id).getBoundingClientRect().top - topOf(scroller) - held.below;
        scroller.scrollTop = Math.round(scroller.scrollTop + moved);
    }
}

function scrollToEnd(log) {
    const scroller = scrollerOf(log);
    scroller.scrollTop = scroller.scrollHeight;
}

function followEnd() {
    const log = document.querySelector("#thread .log");
    if (log) {
        scrollToEnd(log);
    }
}

async function drawThread() {
    const thread = el("thread");
    if (!thread) {
        return;
    }
    const draw = ++threadDraws;
    if (!peer) {
        thread.replaceChildren(node("p", "empty", t("Pick a conversation")));
        return;
    }
    const shown = peer;
    const lines = await call("GET", base() + "/messages?peer=" + encodeURIComponent(shown) + "&limit=100");
    if (draw !== threadDraws) {
        return;
    }
    const log = node("div", "log");
    for (const line of lines.slice().reverse()) {
        log.append(lineNode(line));
    }
    const composer = thread.querySelector(".composer");
    let place = null;
    if (composer && composer.dataset.peer === shown) {
        const old = thread.querySelector(".log");
        place = readPlace(old);
        old.replaceWith(log);
    } else {
        const head = node("div", "thread-head");
        head.append(node("span", "thread-name", nameOf(shown)),
            clearButton(shown, false), clearButton(shown, true));
        editing = null;
        const fresh = composerFor(shown);
        thread.replaceChildren(head, log, fresh);
        fresh.querySelector(".field").focus();
    }
    restorePlace(log, place);
}

function clearButton(chatPeer, everyone) {
    const button = node("button", "btn btn-quiet",
        everyone ? t("Clear for everyone") : t("Clear for me"));
    button.type = "button";
    button.onclick = async () => {
        const question = everyone
            ? t("The conversation is deleted on both sides. Continue?")
            : t("The conversation is deleted here. Continue?");
        if (!window.confirm(question)) {
            return;
        }
        await call("POST", base() + "/chats/" + chatPeer + "/clear", {everyone});
        await drawChats();
        await drawThread();
    };
    return button;
}

function composerFor(chatPeer) {
    const composer = node("form", "composer");
    composer.dataset.peer = chatPeer;
    const field = node("input", "field");
    field.type = "text";
    field.placeholder = t("Write a message");
    field.autocomplete = "off";
    const send = node("button", "btn", t("Send"));
    send.type = "submit";
    composer.append(field, send);
    composer.onsubmit = async (event) => {
        event.preventDefault();
        const text = field.value;
        if (!text) {
            return;
        }
        const target = editing;
        setEditing(null);
        if (target) {
            await call("POST", base() + "/messages/" + target.messageId, {peer: chatPeer, text});
        } else {
            await call("POST", base() + "/messages", {peer: chatPeer, text});
            followEnd();
        }
        await drawThread();
        await drawChats();
    };
    return composer;
}

function setEditing(line) {
    editing = line;
    const composer = el("thread").querySelector(".composer");
    const field = composer.querySelector(".field");
    field.placeholder = line ? t("Edit the message") : t("Write a message");
    field.value = line ? line.text : "";
    composer.querySelector(".btn").textContent = line ? t("Save") : t("Send");
    field.focus();
}

const kDeliveryMarks = {
    sending: ["is-sending", "◷", N_("Sending")],
    delivered: ["is-delivered", "✓", N_("Accepted by their server")],
    read: ["is-read", "✓✓", N_("Read")],
};

function deliveryMark(status) {
    const known = kDeliveryMarks[status];
    if (known) {
        const mark = node("span", "delivery " + known[0], known[1]);
        mark.title = t(known[2]);
        mark.setAttribute("aria-label", t(known[2]));
        return mark;
    }
    const failed = node("span", "delivery is-failed", "!");
    failed.title = t("Not delivered");
    failed.setAttribute("aria-label", failed.title);
    return failed;
}

function markupActions(chatPeer, bubble) {
    const say = (text, failed = false) => {
        const said = node("p", "markup-said" + (failed ? " error-text" : ""), text);
        bubble.append(said);
        window.setTimeout(() => said.remove(), kSaidShownMs);
    };
    return {
        send: async (text) => {
            try {
                await call("POST", base() + "/messages", {peer: chatPeer, text});
                followEnd();
                await drawThread();
                await drawChats();
            } catch (error) {
                say(error.message, true);
            }
        },
        sendTitle: t("Send"),
        alias: (name) => {
            aliasToAdd = name;
            go(accountId, "contacts");
        },
        aliasTitle: t("Add a contact"),
        link: (address) => {
            if (window.confirm(t("This is an external link. The site will probably learn your IP address.")
                + "\n\n" + address)) {
                window.open(address, "_blank", "noopener,noreferrer");
            }
        },
        copy: async (text) => {
            try {
                await window.bazarishCopy.copy(text);
                say(t("Copied to clipboard"));
            } catch (error) {
                say(t("Select it and copy"));
            }
        },
        copyTitle: t("Copy"),
    };
}

function lineNode(line) {
    const isNote = line.type !== "text";
    const held = node("div", "line" + (line.outgoing ? " is-out" : "")
        + (isNote ? " is-note" : ""));
    held.dataset.id = line.id;

    const bubble = node("div", "bubble");
    if (isNote) {
        bubble.textContent = "[" + line.type + "] " + (line.text || "");
    } else {
        window.bazarishMarkup.draw(bubble, line.text, t("Contact"), markupActions(peer, bubble));
    }
    if (line.keyboard) {
        const keys = node("div", "keys");
        for (const row of line.keyboard) {
            for (const button of row) {
                keys.append(node("span", "key", button.text));
            }
        }
        bubble.append(keys);
    }
    held.append(bubble);

    if (line.reactions && line.reactions.length > 0) {
        const reactions = node("div", "reactions");
        for (const reaction of line.reactions) {
            const chip = node("span", "reaction" + (reaction.reactor === "me" ? " is-mine" : ""),
                reaction.emoji);
            chip.title = reaction.reactor === "me" ? t("you") : nameOf(reaction.reactor);
            reactions.append(chip);
        }
        held.append(reactions);
    }

    const meta = node("div", "line-meta");
    meta.textContent = when(line.sentAt);
    if (line.edited) {
        meta.append(node("span", "edited", t(" · edited")));
    }
    if (line.outgoing && line.status) {
        meta.append(deliveryMark(line.status));
    }
    held.append(meta);

    if (line.messageId) {
        held.append(toolsFor(line));
    }
    return held;
}

function toolsFor(line) {
    const tools = node("div", "line-tools");
    for (const emoji of kReactions) {
        const mine = (line.reactions || []).some(
            (reaction) => reaction.reactor === "me" && reaction.emoji === emoji);
        const button = node("button", "line-tool", emoji);
        button.type = "button";
        button.title = mine ? t("take it back") : t("react");
        button.onclick = async () => {
            await call("POST", base() + "/reactions",
                {peer, messageId: line.messageId, emoji: mine ? "" : emoji});
            await drawThread();
        };
        tools.append(button);
    }
    if (line.outgoing && line.type === "text") {
        const edit = node("button", "line-tool", t("edit"));
        edit.type = "button";
        edit.onclick = () => setEditing(line);
        const drop = node("button", "line-tool", t("delete"));
        drop.type = "button";
        drop.onclick = async () => {
            if (!window.confirm(t("Delete the message on both sides?"))) {
                return;
            }
            await call("DELETE", base() + "/messages/" + line.messageId
                + "?peer=" + encodeURIComponent(peer));
            await drawThread();
            await drawChats();
        };
        tools.append(edit, drop);
    }
    return tools;
}

async function viewContacts() {
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Contacts")));

    const account = await call("GET", base());
    const automatic = node("label", "check check-lead");
    const accepts = node("input");
    accepts.type = "checkbox";
    accepts.checked = account.acceptsContacts;
    automatic.append(accepts, node("span", null, t("Accept contact requests automatically")));
    accepts.onchange = async () => {
        failure.textContent = "";
        try {
            await call("POST", base(), {action: "accept-contacts", accepts: accepts.checked});
        } catch (error) {
            accepts.checked = !accepts.checked;
            showError(failure, error);
        }
    };
    view.append(automatic);

    const rows = node("div", "rows");
    const contacts = await call("GET", base() + "/contacts");
    if (contacts.length === 0) {
        rows.append(node("p", "empty", t("Nobody yet")));
    }
    for (const contact of contacts) {
        const row = node("button", "row");
        row.type = "button";
        const keys = node("span", "row-keys");
        keys.append(node("span", "row-key", contact.name || t("no name yet")));
        keys.append(node("span", "row-dest", contact.fingerprint));
        row.append(keys);
        const tags = node("span", "row-tags");
        if (contact.pending) {
            tags.append(node("span", "tag is-pending",
                contact.accepting ? t("accepting...") : t("pending")));
        }
        row.append(tags);
        const action = node("span", "row-quota", contact.pending
            ? (contact.accepting ? "" : t("Accept")) : t("Open the chat"));
        row.append(action);
        row.disabled = contact.accepting;
        row.onclick = async () => {
            if (!contact.pending) {
                peer = contact.fingerprint;
                go(accountId, "chats");
                return;
            }
            row.disabled = true;
            failure.textContent = "";
            try {
                await call("POST", base() + "/contacts", {accept: contact.fingerprint});
                await render();
            } catch (error) {
                row.disabled = false;
                showError(failure, error);
            }
        };
        rows.append(row);
    }
    const failure = node("p", "hint view-status");
    view.append(rows, failure);

    const add = node("article", "panel-box");
    add.append(node("p", "block-title", t("Add a contact")));
    const invite = node("input", "field");
    invite.type = "text";
    invite.placeholder = t("Invite link or %1alias", kAliasSigil);
    invite.value = aliasToAdd;
    aliasToAdd = "";
    const intro = node("input", "field");
    intro.type = "text";
    intro.placeholder = t("a line to introduce yourself");
    add.append(node("label", "field-label", t("Invite or alias")), invite);
    add.append(node("label", "field-label", t("Message")), intro);
    const sendFailure = node("p", "hint");
    const footer = node("p", "form-footer");
    const send = node("button", "btn", t("Send request"));
    send.onclick = async () => {
        try {
            const typed = invite.value.trim();
            await call("POST", base() + "/contacts", typed.startsWith(kAliasSigil)
                ? {alias: typed, text: intro.value}
                : {invite: typed, text: intro.value});
            await render();
        } catch (error) {
            showError(sendFailure, error);
        }
    };
    footer.append(send);
    add.append(footer, sendFailure);
    view.append(add);
    return view;
}

function aliasFull(alias) {
    return alias.alias + (alias.word ? "-" + alias.word : "");
}

function aliasState(alias) {
    const until = t("%1 USD/year", alias.priceUsd) + ", "
        + t("until %1", new Date(alias.notAfter * kMsPerSecond).toISOString().slice(0, kDateChars));
    if (!alias.resolving) {
        return until + ", " + t("answers nobody");
    }
    return until + ", " + (alias.live ? t("leads here") : t("pointing it here..."));
}

function aliasProblemText(answer) {
    if (answer.problem === "length") {
        return t("An alias must be %1 to %2 characters long", answer.min, answer.max);
    }
    if (answer.problem === "chars") {
        return t("An alias may contain only Latin letters and digits");
    }
    if (answer.problem === "word") {
        return t("The word after the dash is 1 to %1 Latin letters and digits", answer.max);
    }
    return "";
}

function svgSource(svg) {
    return "data:image/svg+xml;charset=utf-8," + encodeURIComponent(svg);
}

async function showTextQr(text) {
    const answer = await call("POST", base() + "/aliases", {qr: text});
    showQr(svgSource(answer.svg));
}

function codeBox(code, note) {
    const box = node("div", "block");
    box.append(node("pre", "copy", code));
    if (note) {
        box.append(node("p", "hint", note));
    }
    const qr = node("button", "btn btn-quiet btn-copy", t("QR code"));
    qr.type = "button";
    qr.onclick = () => showTextQr(code);
    box.append(qr);
    decorateCopies(box);
    return box;
}

function countdownText(until) {
    const left = Math.max(0, until - Math.floor(Date.now() / kMsPerSecond));
    return Math.floor(left / kSecondsPerMinute) + ":"
        + String(left % kSecondsPerMinute).padStart(kClockDigits, "0");
}

function trocadorUrl(address) {
    return kTrocadorPayUrl + "&address=" + encodeURIComponent(address) + "&ref=" + kTrocadorRef;
}

function moneroUri(address, xmr) {
    return "monero:" + address + (xmr ? "?tx_amount=" + xmr : "");
}

function aliasDoneText(done) {
    const usd = done.usd || 0;
    const said = {
        "point": t("Done"),
        "deposit.open": t("Opened"),
        "deposit.redeem": t("%1 USD taken", usd),
        "deposit.remove": t("Deleted"),
        "buy": t("Bought"),
        "renew": t("Renewed"),
        "accept": t("Taken"),
        "tokens.take": t("%1 USD received", usd)
            + (done.storageUsd ? ". " + t("%1 USD paid for the wallet storage", done.storageUsd) : ""),
        "cell.make": t("Wallet storage created"),
        "gift.return": usd === 0 ? t("The code was already used") : t("%1 USD returned", usd),
    };
    return said[done.action] || "";
}

function aliasRunningText(body) {
    if (body.action === undefined) {
        return body.resolving ? t("Pointing %1 here", body.alias) : t("Unpointing %1", body.alias);
    }
    const said = {
        "deposit.open": t("Opening a deposit"),
        "deposit.redeem": t("Taking the deposit into the wallet"),
        "deposit.remove": t("Deleting the deposit"),
        buy: t("Buying %1", body.subject),
        renew: t("Renewing %1", body.subject),
        receive: t("Making a receiving code for %1", body.subject),
        offer: t("Giving %1 away", body.subject),
        accept: t("Taking %1", body.subject),
        "tokens.give": t("Sending %1 USD", body.usd),
        "tokens.take": t("Receiving into the wallet"),
        "gift.return": t("Receiving into the wallet"),
        "cell.make": t("Creating the wallet storage"),
    };
    return said[body.action] || "";
}

async function viewAliases() {
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Aliases")));
    let state = await call("GET", base() + "/aliases");
    let pending = null;
    let queued = null;
    let backgroundError = false;
    let chosenDeposit = "";
    const askedQuote = {};
    let lastDepositCheck = 0;
    let buyUsd = 0;

    const status = node("p", "hint view-status");
    const summary = node("article", "panel-box");
    const balanceRow = node("div", "balance-row");
    const balance = node("p", "view-title");
    const balanceSpin = node("span", "spinner");
    const balanceNote = node("span", "hint balance-note");
    balanceRow.append(balance, balanceSpin, balanceNote);
    const shortNote = node("p", "hint");
    const storage = node("div");
    const storageButton = node("button", "btn");
    const storageFooter = node("p", "form-footer");
    storageFooter.append(storageButton);
    storage.append(node("p", "hint",
        t("The wallet storage syncs the wallet between devices. Without it the wallet is kept only here.")), storageFooter);
    summary.append(balanceRow, shortNote, storage);

    const mine = node("article", "panel-box");
    mine.append(node("p", "block-title", t("My aliases")));
    const rows = node("div", "rows");
    const checkNote = node("p", "hint");
    const check = node("button", "btn", t("Check aliases"));
    const checkFooter = node("p", "form-footer");
    checkFooter.append(check);
    mine.append(rows, checkNote, checkFooter);

    const buy = node("article", "panel-box");
    buy.append(node("p", "block-title", t("Buy an alias")));
    const buyName = node("input", "field");
    buyName.type = "text";
    buyName.placeholder = t("name or name-word");
    const buyPrice = node("p", "hint");
    const buyWallet = node("p", "hint");
    const buyButton = node("button", "btn", t("Buy for one year"));
    const buyFooter = node("p", "form-footer");
    buyFooter.append(buyButton);
    buy.append(node("label", "field-label", t("Alias, with a word after a dash if wanted")), buyName,
        buyPrice, buyWallet, buyFooter);

    const receive = node("article", "panel-box");
    receive.append(node("p", "block-title", t("Receive an alias")));
    const receiveName = node("input", "field");
    receiveName.type = "text";
    const receiveProblem = node("p", "hint");
    const receiveCode = node("div");
    const receiveMake = node("button", "btn", t("Make a receiving code"));
    const receiveMakeFooter = node("p", "form-footer");
    receiveMakeFooter.append(receiveMake);
    const offerInput = node("input", "field");
    offerInput.type = "text";
    const takeAlias = node("button", "btn", t("Take the alias"));
    const takeFooter = node("p", "form-footer");
    takeFooter.append(takeAlias);
    receive.append(
        node("p", "hint", t("Give the receiving code to the holder, take the alias with the offer code they return")),
        node("label", "field-label", t("Alias to receive")), receiveName, receiveProblem, receiveMakeFooter,
        receiveCode, node("label", "field-label", t("Offer code")), offerInput, takeFooter);

    const wallet = node("article", "panel-box");
    wallet.append(node("p", "block-title", t("Wallet")));
    const walletIntro = node("p", "hint", t("The wallet is paid in Monero through a deposit address"));
    const depositBox = node("div");
    const depositUsd = node("input", "field");
    depositUsd.type = "number";
    depositUsd.min = "1";
    depositUsd.value = String(kDefaultDepositUsd);
    const depositPay = node("div");
    const depositList = node("div", "rows deposit-list");
    const openDeposit = node("button", "btn", t("New deposit address"));
    const depositsFull = node("p", "hint");
    const openFooter = node("p", "form-footer");
    openFooter.append(openDeposit);
    wallet.append(walletIntro, depositBox, node("label", "field-label", t("Rate calculator")), depositUsd,
        depositPay, depositList, depositsFull, openFooter);

    const transfers = node("article", "panel-box");
    transfers.append(node("p", "block-title", t("Send from the wallet")));
    const sendSum = node("input", "field");
    sendSum.type = "number";
    sendSum.min = "1";
    const sendButton = node("button", "btn", t("Make a code"));
    const sendFooter = node("p", "form-footer");
    sendFooter.append(sendButton);
    const sentCode = node("div");
    const takeCode = node("input", "field");
    takeCode.type = "text";
    const takeButton = node("button", "btn", t("Receive"));
    const takeTokensFooter = node("p", "form-footer");
    takeTokensFooter.append(takeButton);
    const takeStorage = node("p", "hint");
    const gifts = node("div", "rows");
    const takeBlock = node("div", "block");
    takeBlock.append(node("p", "block-title", t("Receive into the wallet")),
        node("label", "field-label", t("Transfer code")), takeCode, takeStorage, takeTokensFooter);
    const giftsBlock = node("div", "block");
    giftsBlock.append(node("p", "block-title", t("Recent transfers")), gifts);
    transfers.append(
        node("p", "hint", t("The balance is handed over through a code. Whoever uses the code first receives it.")),
        node("label", "field-label", t("Sum, USD")), sendSum, sendFooter, sentCode, takeBlock, giftsBlock);

    const walletOf = () => state.wallet || {balanceUsd: undefined, deposits: [], gifts: [], ready: false};
    const currentDeposit = () => {
        const deposits = walletOf().deposits;
        return deposits.find((deposit) => deposit.id === chosenDeposit) || deposits[0] || null;
    };
    const quoted = (deposit) => deposit !== null && deposit.quoteUntil !== undefined
        && deposit.quoteUntil > Math.floor(Date.now() / kMsPerSecond);
    const inBackground = (action) => kAliasBackgroundActions.includes(action);
    const asking = () => state.busy !== "" || pending !== null;
    const busy = () => queued !== null
        || (asking() && !inBackground(pending !== null ? pending.action : state.busy));

    const act = async (body, onDone) => {
        const action = body.action || "point";
        if (!inBackground(action)) {
            status.textContent = "";
            backgroundError = false;
        }
        if (asking()) {
            queued = {body, onDone, label: aliasRunningText(body)};
            draw();
            return;
        }
        const started = {action, onDone, accepted: false, label: aliasRunningText(body)};
        pending = started;
        draw();
        try {
            state = await call("POST", base() + "/aliases", body);
            started.accepted = true;
            draw();
        } catch (error) {
            pending = null;
            draw();
            backgroundError = inBackground(action);
            showError(status, error);
        }
        sendQueued();
    };

    const sendQueued = () => {
        if (queued === null || asking()) {
            return;
        }
        const next = queued;
        queued = null;
        act(next.body, next.onDone);
    };

    const settle = () => {
        if (pending === null || !pending.accepted || state.busy !== "" || !state.done
            || state.done.action !== pending.action) {
            return;
        }
        const finished = pending;
        pending = null;
        lastDepositCheck = Date.now();
        if (!state.done.ok) {
            if (finished.action !== "deposit.check") {
                backgroundError = inBackground(finished.action);
                showError(status, new Error(state.done.error));
            }
            return;
        }
        if (inBackground(finished.action)) {
            if (backgroundError) {
                status.textContent = "";
            }
            return;
        }
        status.textContent = aliasDoneText(state.done);
        if (finished.onDone) {
            finished.onDone(state.done);
        }
    };

    const giveAway = (alias) => {
        const giving = node("dialog", "form-sheet");
        const receiving = node("input", "field");
        receiving.type = "text";
        const offerCode = node("div");
        const makeOffer = node("button", "btn", t("Make an offer code"));
        makeOffer.onclick = () => {
            if (receiving.value.trim() === "") {
                return;
            }
            act({action: "offer", subject: alias, code: receiving.value.trim()}, (done) => {
                offerCode.replaceChildren(codeBox(done.code));
            });
        };
        const close = node("button", "btn btn-quiet", t("Close"));
        close.type = "button";
        close.onclick = () => giving.close();
        const offerFooter = node("p", "form-footer");
        offerFooter.append(close, makeOffer);
        giving.append(node("p", "block-title", t("Give away")),
            node("p", "hint", t("Ask the receiver for a receiving code and make an offer code from it")),
            node("label", "field-label", t("Receiving code")), receiving, offerFooter, offerCode);
        giving.onclose = () => giving.remove();
        document.body.append(giving);
        giving.showModal();
    };

    const drawHeld = () => {
        const openMenu = rows.querySelector(".row-menu[open]");
        const openAlias = openMenu === null ? null : openMenu.dataset.alias;
        rows.textContent = "";
        if (state.aliases.length === 0) {
            rows.append(node("p", "empty", t("No aliases yet")));
        }
        for (const alias of state.aliases) {
            const row = node("div", "row");
            const keys = node("span", "row-keys");
            const name = node("span", "row-key", kAliasSigil + aliasFull(alias));
            name.dataset.copy = kAliasSigil + aliasFull(alias);
            keys.append(name, node("span", "row-dest", aliasState(alias)));
            const actions = node("span", "row-actions");
            const toggle = node("button", "btn btn-copy row-button",
                alias.resolving ? t("Point nowhere") : t("Point here"));
            toggle.disabled = busy();
            toggle.onclick = () => act({alias: alias.alias, resolving: !alias.resolving});
            const menu = rowMenu();
            menu.box.dataset.alias = alias.alias;
            menu.box.open = alias.alias === openAlias;
            const renew = node("button", "row-menu-item", t("Renew for a year"));
            renew.type = "button";
            renew.title = t("%1 USD a year", alias.priceUsd);
            renew.disabled = busy() || walletOf().balanceUsd === undefined
                || walletOf().balanceUsd < alias.priceUsd;
            renew.onclick = () => {
                menu.box.open = false;
                if (confirmed(t("Renew %1?", kAliasSigil + aliasFull(alias)),
                    t("%1 USD will be taken from the wallet", alias.priceUsd))) {
                    act({action: "renew", subject: alias.alias});
                }
            };
            const give = node("button", "row-menu-item", t("Give away"));
            give.type = "button";
            give.onclick = () => {
                menu.box.open = false;
                giveAway(alias.alias);
            };
            menu.list.append(renew, give);
            actions.append(toggle);
            row.append(keys, actions, menu.box);
            rows.append(row);
        }
        decorateCopies(rows);
        check.disabled = state.checking;
        check.textContent = state.checking ? t("Asking...") : t("Check aliases");
        checkNote.textContent = state.checked && !(state.checked.ok && state.aliases.length === 0)
            ? state.checked.note : "";
    };

    const drawDeposit = () => {
        const deposit = currentDeposit();
        depositBox.textContent = "";
        if (deposit === null) {
            depositPay.textContent = "";
            payAsked = "";
            if (state.wallet) {
                depositBox.append(node("p", "empty", t("No deposits yet")));
            }
            return;
        }
        depositBox.append(node("label", "field-label", t("Deposit address")));
        const address = node("pre", "copy", deposit.address);
        depositBox.append(address);
        const qr = node("button", "btn btn-quiet btn-copy", t("QR code"));
        qr.type = "button";
        qr.onclick = () => showTextQr(moneroUri(deposit.address, ""));
        const trocador = node("a", "hint", t("Pay with another cryptocurrency via %1", "Trocador"));
        trocador.href = trocadorUrl(deposit.address);
        trocador.target = "_blank";
        trocador.rel = "noopener noreferrer";
        depositBox.append(qr, trocador);
        if (deposit.known) {
            depositBox.append(node("p", "hint", t("Received: %1 USD", deposit.credited)));
        } else if (deposit.failure) {
            depositBox.append(node("p", "hint error-text", deposit.failure));
        }
        if (quoted(deposit)) {
            depositBox.append(node("p", "hint",
                t("1 XMR = %1 USD, fixed for %2", deposit.rateText, countdownText(deposit.quoteUntil))));
        } else if (deposit.known) {
            depositBox.append(node("p", "hint", t("Waiting for the registry's XMR/USD rate")));
        }
        if (deposit.known && deposit.takeable > 0) {
            const take = node("button", "btn", t("Take %1 USD into the wallet", deposit.takeable));
            take.disabled = busy();
            take.onclick = () => act({action: "deposit.redeem", subject: deposit.id});
            depositBox.append(take);
            if (deposit.feeUsd > 0) {
                depositBox.append(node("p", "hint", t("Less a one-time %1 USD for the wallet storage", deposit.feeUsd)));
            }
        }
        decorateCopies(depositBox);
        drawPay(deposit);
    };

    let payAsked = "";
    const drawPay = async (deposit) => {
        const usd = parseInt(depositUsd.value, 10) || 0;
        if (!quoted(deposit) || usd <= 0) {
            depositPay.textContent = "";
            payAsked = "";
            return;
        }
        const key = deposit.id + ":" + deposit.quoteUntil + ":" + usd;
        if (key === payAsked) {
            return;
        }
        payAsked = key;
        try {
            const answer = await call("POST", base() + "/aliases", {xmr: {deposit: deposit.id, usd}});
            if (payAsked !== key || !answer.xmr) {
                return;
            }
            depositPay.textContent = "";
            const line = node("p", "hint", t("Send exactly %1 XMR to get %2 USD", answer.xmr, usd));
            const qr = node("button", "btn btn-quiet btn-copy", t("QR code"));
            qr.type = "button";
            qr.onclick = () => showTextQr(moneroUri(deposit.address, answer.xmr));
            depositPay.append(line, qr);
            if (deposit.feeUsd > 0) {
                depositPay.append(node("p", "hint",
                    t("Including a one-time %1 USD for the wallet storage", deposit.feeUsd)));
            }
        } catch (error) {
            showError(depositPay, error);
        }
    };
    depositUsd.oninput = () => drawPay(currentDeposit());

    const drawDeposits = () => {
        const all = walletOf().deposits;
        depositList.textContent = "";
        depositList.hidden = all.length < 2;
        if (all.length > 1) {
            const shown = currentDeposit();
            for (const deposit of all) {
                const row = node("div", "row");
                const keys = node("span", "row-keys");
                keys.append(node("span", "row-key", deposit.address.slice(0, kShortAddressChars) + "..."),
                    node("span", "row-dest", deposit.known ? t("Received: %1 USD", deposit.credited) : ""));
                const pick = node("button", "btn btn-quiet btn-copy row-button", t("Select"));
                pick.onclick = () => {
                    chosenDeposit = deposit.id;
                    draw();
                };
                const remove = node("button", "btn btn-quiet btn-copy row-button", t("Delete"));
                remove.disabled = busy();
                remove.onclick = () => {
                    if (window.confirm(t("Delete the deposit?") + " "
                        + t("Payments to this address will no longer show in the wallet."))) {
                        act({action: "deposit.remove", subject: deposit.id});
                    }
                };
                pick.hidden = deposit.id === shown.id;
                row.append(keys, pick, remove);
                depositList.append(row);
            }
        }
        const max = walletOf().maxDeposits || 0;
        openDeposit.disabled = busy() || (max > 0 && all.length >= max);
        depositsFull.textContent = max > 0 && all.length >= max ? t("At most %1 deposits", max) : "";
    };

    const drawGifts = () => {
        gifts.textContent = "";
        const all = walletOf().gifts;
        giftsBlock.hidden = all.length === 0;
        for (const gift of all) {
            const row = node("div", "row");
            row.append(node("span", "row-keys", t("%1 USD, valid until %2", gift.usd,
                new Date(gift.until * kMsPerSecond).toISOString().slice(0, kDateChars))));
            const show = node("button", "btn btn-quiet btn-copy row-button", t("Show the code"));
            show.disabled = busy();
            show.onclick = () => act({action: "gift.code", subject: gift.id}, (done) => {
                sentCode.replaceChildren(codeBox(done.code, t("The code works once")));
            });
            const back = node("button", "btn btn-quiet btn-copy row-button", t("Return to the wallet"));
            back.disabled = busy();
            back.onclick = () => act({action: "gift.return", subject: gift.id});
            row.append(show, back);
            gifts.append(row);
        }
    };

    const draw = () => {
        settle();
        const held = walletOf();
        balance.textContent = t("Balance: %1 USD", held.balanceUsd === undefined ? "..." : held.balanceUsd);
        balanceSpin.hidden = queued === null && !asking();
        balanceNote.textContent = queued !== null ? queued.label : (pending !== null ? pending.label : "");
        shortNote.textContent = state.renewalShort ? t("The wallet does not cover the next renewal") : "";
        buyWallet.textContent = held.balanceUsd === undefined ? "" : t("Balance: %1 USD", held.balanceUsd);
        storage.hidden = held.ready || !held.balanceUsd;
        storageButton.textContent = t("Create the wallet storage for %1 USD", held.storageFeeUsd);
        storageButton.disabled = busy() || held.balanceUsd < held.storageFeeUsd;
        takeStorage.hidden = held.ready || held.storageFeeUsd === undefined;
        takeStorage.textContent = takeStorage.hidden ? ""
            : t("A transfer above %1 USD pays %1 USD once for the wallet storage, which syncs the wallet between devices",
                held.storageFeeUsd);
        for (const button of [receiveMake, takeAlias, sendButton, takeButton]) {
            button.disabled = busy();
        }
        buyButton.disabled = busy() || buyUsd === 0 || held.balanceUsd === undefined || held.balanceUsd < buyUsd;
        drawHeld();
        drawDeposit();
        drawDeposits();
        drawGifts();
    };

    check.onclick = async () => {
        checkNote.textContent = "";
        try {
            state = await call("POST", base() + "/aliases", {check: true});
            draw();
        } catch (error) {
            showError(checkNote, error);
        }
    };
    buyName.oninput = async () => {
        const typed = buyName.value.trim();
        buyUsd = 0;
        draw();
        if (typed === "") {
            buyPrice.textContent = "";
            return;
        }
        try {
            const answer = await call("POST", base() + "/aliases", {price: typed});
            if (buyName.value.trim() === typed) {
                buyUsd = answer.problem ? 0 : answer.usd;
                buyPrice.textContent = answer.problem ? aliasProblemText(answer) : t("%1 USD a year", answer.usd);
                draw();
            }
        } catch (error) {
            showError(buyPrice, error);
        }
    };
    buyButton.onclick = () => {
        if (buyName.value.trim() !== "") {
            act({action: "buy", subject: buyName.value.trim()}, () => {
                buyName.value = "";
                buyPrice.textContent = "";
                buyUsd = 0;
            });
        }
    };
    receiveMake.onclick = () => {
        if (receiveName.value.trim() !== "") {
            act({action: "receive", subject: receiveName.value.trim()}, (done) => {
                receiveCode.replaceChildren(codeBox(done.code));
            });
        }
    };
    takeAlias.onclick = () => {
        if (receiveName.value.trim() !== "" && offerInput.value.trim() !== "") {
            act({action: "accept", subject: receiveName.value.trim(), code: offerInput.value.trim()}, () => {
                offerInput.value = "";
                receiveCode.textContent = "";
            });
        }
    };
    openDeposit.onclick = () => act({action: "deposit.open"}, () => {
        chosenDeposit = "";
    });
    sendButton.onclick = () => {
        const usd = parseInt(sendSum.value, 10) || 0;
        if (usd > 0) {
            act({action: "tokens.give", usd}, (done) => {
                sendSum.value = "";
                sentCode.replaceChildren(node("p", "hint", t("%1 USD left the wallet", done.usd)),
                    codeBox(done.code, t("The code is shown only once")));
            });
        }
    };
    storageButton.onclick = () => act({action: "cell.make"});
    takeButton.onclick = () => {
        if (takeCode.value.trim() !== "") {
            act({action: "tokens.take", code: takeCode.value.trim()}, () => {
                takeCode.value = "";
            });
        }
    };

    const upkeep = () => {
        if (asking()) {
            return;
        }
        const deposit = currentDeposit();
        if (deposit === null || !deposit.known || !wallet.isConnected || wallet.closest("[hidden]")) {
            return;
        }
        if (!quoted(deposit)) {
            const until = deposit.quoteUntil || 0;
            if (askedQuote[deposit.id] !== until) {
                askedQuote[deposit.id] = until;
                act({action: "deposit.quote", subject: deposit.id});
            }
            return;
        }
        if (deposit.takeable === 0 && Date.now() - lastDepositCheck >= kDepositCheckMs) {
            act({action: "deposit.check", subject: deposit.id});
        }
    };

    const tick = async () => {
        if (!view.isConnected) {
            return;
        }
        try {
            state = await ask("GET", base() + "/aliases");
            draw();
            sendQueued();
            upkeep();
        } catch (error) {
            showError(status, error);
        }
        setTimeout(tick, asking() || state.checking ? kPollMs : kAliasIdlePollMs);
    };

    view.append(summary, status, tabbed([mine, buy, receive, wallet, transfers]));
    draw();
    if (state.busy === "") {
        act({action: "refresh"});
    }
    setTimeout(tick, kPollMs);
    return view;
}

async function viewSign() {
    const account = await call("GET", base());
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Sign")));
    view.append(node("p", "hint",
        t("Paste the challenge from a site that signs in with a Bazarish key. The signature lets you in there as %1.",
            labelOf(account))));

    const box = node("article", "panel-box");
    const challenge = node("textarea", "field");
    challenge.rows = 5;
    challenge.placeholder = t("Paste the challenge");
    box.append(node("label", "field-label", t("Challenge from the site")), challenge);

    const consumer = node("div");
    const signature = node("pre", "copy");
    const signed = node("div");
    signed.hidden = true;
    signed.append(node("label", "field-label", t("Signature")), signature);
    const failure = node("p", "hint");
    const footer = node("p", "form-footer");
    const sign = node("button", "btn", t("Sign"));
    sign.disabled = true;

    const describe = async () => {
        signed.hidden = true;
        failure.textContent = "";
        consumer.textContent = "";
        const typed = challenge.value.trim();
        sign.disabled = true;
        if (!typed) {
            return;
        }
        const seen = await call("POST", base() + "/sign", {challenge: typed});
        if (challenge.value.trim() !== typed) {
            return;
        }
        if (!seen.ok) {
            consumer.append(node("p", "hint", t("This challenge cannot be signed: %1", seen.problem)));
            return;
        }
        consumer.append(node("p", "field-label", t("You are signing in to")));
        consumer.append(node("p", "block-title", seen.name));
        for (const place of seen.place) {
            consumer.append(node("p", "row-dest", place));
        }
        if (seen.role) {
            consumer.append(node("p", "hint", t("as %1", seen.role)));
        }
        consumer.append(node("p", "hint", seen.place.length > 1
            ? t("Do not sign if the site you came from is not in the list")
            : t("Do not sign if this is not the site you came from")));
        sign.disabled = false;
    };
    challenge.oninput = () => describe().catch((error) => {
        showError(failure, error);
    });

    sign.onclick = async () => {
        failure.textContent = "";
        try {
            const answer = await call("POST", base() + "/sign",
                {challenge: challenge.value.trim(), sign: true});
            signature.textContent = answer.signature;
            signed.hidden = false;
            decorateCopies(box);
        } catch (error) {
            showError(failure, error);
        }
    };
    footer.append(sign);
    box.append(consumer, footer, signed, failure);
    view.append(box);
    return view;
}

const kSite = "https://bazarish.org/";
const kBotApiPage = "bot-api.html";

function botApiDocs() {
    return kSite + (language === "en" ? "" : language + "/") + kBotApiPage;
}

function linkedText(text, href) {
    const holder = node("span");
    const match = /^(.*)\[(.*)\](.*)$/.exec(text);
    if (!match) {
        holder.textContent = text;
        return holder;
    }
    const link = node("a", null, match[2]);
    link.href = href;
    link.target = "_blank";
    link.rel = "noopener";
    holder.append(match[1], link, match[3]);
    return holder;
}

function tokenRow(token) {
    const row = node("div", "row");
    const keys = node("span", "row-keys");
    keys.append(node("span", "row-key", token.name));
    keys.append(node("span", "row-dest",
        t("issued %1", new Date(token.createdAt * 1000).toLocaleDateString())));
    row.append(keys, node("span", "row-tags"));
    const revoke = node("button", "btn btn-danger btn-copy", t("Revoke"));
    revoke.onclick = async () => {
        if (!confirmed(t("Revoke the token?"), token.name)) {
            return;
        }
        await call("DELETE", base() + "/tokens/" + encodeURIComponent(token.name));
        await render();
    };
    row.append(revoke);
    return row;
}

async function viewApi() {
    const account = await call("GET", base());
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("API")));
    view.append(node("p", "hint",
        t("The API takes a token in the Authorization header. A token opens this account only. It is shown once, when issued.")));

    const rows = node("div", "rows");
    const none = node("p", "empty", t("No tokens issued"));
    none.hidden = account.tokens.length > 0;
    rows.append(none);
    for (const token of account.tokens) {
        rows.append(tokenRow(token));
    }

    const issue = node("article", "panel-box");
    issue.append(node("p", "block-title", t("Issue a token")));
    const name = node("input", "field");
    name.type = "text";
    name.placeholder = t("what this token is for");
    issue.append(node("label", "field-label", t("Name")), name);
    const shown = node("pre", "copy");
    shown.hidden = true;
    const failure = node("p", "hint");
    const footer = node("p", "form-footer");
    const make = node("button", "btn", t("Issue"));
    make.onclick = async () => {
        try {
            const token = await call("POST", base() + "/tokens", {name: name.value});
            shown.hidden = false;
            shown.textContent = token.token;
            failure.textContent = "";
            decorateCopies(issue);
            none.hidden = true;
            rows.append(tokenRow({name: name.value, createdAt: Math.floor(Date.now() / 1000)}));
            name.value = "";
        } catch (error) {
            showError(failure, error);
        }
    };
    footer.append(make);
    issue.append(footer, shown, failure);
    view.append(issue);

    const access = node("article", "panel-box");
    access.append(node("p", "block-title", t("Access")));
    access.append(node("label", "field-label", t("Locally, always on")));
    access.append(node("pre", "copy", "http://" + location.host));
    access.append(node("label", "field-label", t("Over I2P")));
    const accessFailure = node("p", "hint");
    const accessFooter = node("p", "form-footer");
    if (account.apiAddress) {
        access.append(node("pre", "copy", account.apiAddress));
        const remove = node("button", "btn btn-danger", t("Remove the I2P address"));
        remove.onclick = async () => {
            if (!window.confirm(t("The address stops answering for good. Continue?"))) {
                return;
            }
            try {
                await call("DELETE", base() + "/api-address");
                await render();
            } catch (error) {
                showError(accessFailure, error);
            }
        };
        accessFooter.append(remove);
    } else {
        access.append(node("p", "hint", t("For non-local use, the API can answer on an I2P address")));
        const add = node("button", "btn", t("Add an I2P address"));
        add.onclick = async () => {
            try {
                await call("POST", base() + "/api-address");
                await render();
            } catch (error) {
                showError(accessFailure, error);
            }
        };
        accessFooter.append(add);
    }
    access.append(accessFooter, accessFailure);
    view.append(access);

    const how = node("article", "panel-box");
    const howTitle = node("p", "block-title");
    howTitle.append(linkedText(t("Example request, more in the [documentation]"), botApiDocs()));
    how.append(howTitle);
    const example = account.kind === "group" ? "/v1/group" : "/v1/events?since=0\\&wait=60";
    how.append(node("pre", "copy",
        "curl -s http://" + location.host + example + " \\\n  -H \"Authorization: Bearer $TOKEN\""));
    if (account.apiAddress) {
        how.append(node("p", "hint", t("Over I2P, through the HTTP proxy of an I2P router:")));
        how.append(node("pre", "copy",
            "curl -s -x " + kI2pHttpProxy + " http://" + account.apiAddress + example
                + " \\\n  -H \"Authorization: Bearer $TOKEN\""));
    }
    view.append(how);

    const issued = node("section", "stack-section");
    issued.append(node("p", "block-title", t("Issued tokens")), rows);
    view.append(issued);
    return view;
}

async function viewAccount() {
    const account = await call("GET", base());
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Account")));

    if (!account.running) {
        view.append(node("p", "empty",
            t("The account is not open: %1", account.status)));
        return view;
    }

    const identity = node("article", "panel-box");
    identity.append(node("p", "block-title", t("Name")));
    const name = node("input", "field");
    name.type = "text";
    name.value = account.name || "";
    identity.append(name);
    const renamed = node("p", "hint");
    const nameFooter = node("p", "form-footer");
    const saveName = node("button", "btn", t("Save"));
    saveName.onclick = async () => {
        try {
            await call("POST", base(), {action: "rename", name: name.value});
            renamed.textContent = t("Saved");
            await drawSidebar();
        } catch (error) {
            showError(renamed, error);
        }
    };
    nameFooter.append(saveName);
    identity.append(nameFooter, renamed);
    identity.append(avatarBlock(account));
    identity.append(statusBlock(account));
    view.append(identity);

    const keys = node("article", "panel-box");
    keys.append(node("p", "block-title", t("Keys")));
    keys.append(node("p", "hint",
        t("A new address replaces this account's destination key. Invite links already handed out stop working. Contacts receive the new card.")));
    const keyResult = node("p", "hint");
    const keyFooter = node("p", "form-footer");
    const fresh = node("button", "btn btn-danger", t("New address"));
    fresh.onclick = async () => {
        if (!window.confirm(t("The old address stops answering. Continue?"))) {
            return;
        }
        keyResult.textContent = t("Creating a new address...");
        try {
            await call("POST", base(), {action: "new-address"});
            keyResult.textContent = t("Created. It is published once its tunnels are built.");
        } catch (error) {
            showError(keyResult, error);
        }
    };
    keyFooter.append(fresh);
    keys.append(keyFooter, keyResult);

    const owed = account.pendingRouting;
    if (owed.length > 0 || account.pendingRegistry) {
        const stuck = node("div", "block");
        stuck.append(node("p", "block-title", t("The new card has not reached all contacts")));
        if (account.pendingRegistry) {
            stuck.append(node("p", "hint",
                t("The alias registry has not accepted the new address yet. It is retried every ten seconds.")));
        }
        for (const owedPeer of owed) {
            const row = node("p", "form-footer");
            row.append(node("span", "hint", owedPeer));
            const said = node("p", "hint");
            const again = node("button", "btn btn-quiet", t("Retry"));
            again.onclick = async () => {
                said.textContent = t("Sending...");
                try {
                    await call("POST", base(), {action: "retry-routing", peer: owedPeer});
                    said.textContent = t("Sent. The list clears on delivery.");
                } catch (error) {
                    showError(said, error);
                }
            };
            row.append(again);
            stuck.append(row, said);
        }
        keys.append(stuck);
    }
    view.append(keys);

    view.append(storageCard(account), exportCard(account));
    view.append(switchOffCard(), removeCard());
    return view;
}

function pictureFrom(file) {
    return new Promise((resolve, reject) => {
        const picture = new Image();
        const address = URL.createObjectURL(file);
        picture.onerror = () => {
            URL.revokeObjectURL(address);
            reject(new Error(t("that file is not a picture")));
        };
        picture.onload = () => {
            URL.revokeObjectURL(address);
            resolve(picture);
        };
        picture.src = address;
    });
}

function cropAvatar(picture) {
    return new Promise((resolve) => {
        const sheet = node("dialog", "crop-sheet");
        sheet.append(node("p", "block-title", t("Position your avatar")));
        const view = node("canvas", "crop-view");
        const ratio = window.devicePixelRatio || 1;
        view.width = kCropView * ratio;
        view.height = kCropView * ratio;
        view.style.width = kCropView + "px";
        const zoom = node("input", "crop-zoom");
        zoom.type = "range";
        zoom.min = "1";
        zoom.max = String(kCropMaxZoom);
        zoom.step = String(kCropZoomStep);
        zoom.value = "1";
        zoom.setAttribute("aria-label", t("Zoom"));
        let turns = 0;
        let shiftX = 0;
        let shiftY = 0;
        const turned = () => turns % 2 === 1;
        const scale = () => {
            const width = turned() ? picture.naturalHeight : picture.naturalWidth;
            const height = turned() ? picture.naturalWidth : picture.naturalHeight;
            return kCropView / Math.min(width, height) * Number(zoom.value);
        };
        const clamp = () => {
            const width = (turned() ? picture.naturalHeight : picture.naturalWidth) * scale();
            const height = (turned() ? picture.naturalWidth : picture.naturalHeight) * scale();
            const spareX = (width - kCropView) / 2;
            const spareY = (height - kCropView) / 2;
            shiftX = Math.max(-spareX, Math.min(spareX, shiftX));
            shiftY = Math.max(-spareY, Math.min(spareY, shiftY));
        };
        const paint = (canvas, side) => {
            const context = canvas.getContext("2d");
            const fit = side / kCropView;
            context.setTransform(1, 0, 0, 1, 0, 0);
            context.clearRect(0, 0, side, side);
            context.translate(side / 2 + shiftX * fit, side / 2 + shiftY * fit);
            context.rotate(turns * kQuarterTurn);
            const drawn = scale() * fit;
            context.drawImage(picture, -picture.naturalWidth * drawn / 2,
                -picture.naturalHeight * drawn / 2, picture.naturalWidth * drawn,
                picture.naturalHeight * drawn);
        };
        const redraw = () => {
            clamp();
            paint(view, view.width);
        };
        let dragFrom = null;
        view.onpointerdown = (event) => {
            dragFrom = {x: event.clientX, y: event.clientY, shiftX, shiftY};
            view.setPointerCapture(event.pointerId);
        };
        view.onpointermove = (event) => {
            if (dragFrom) {
                const shown = kCropView / view.getBoundingClientRect().width;
                shiftX = dragFrom.shiftX + (event.clientX - dragFrom.x) * shown;
                shiftY = dragFrom.shiftY + (event.clientY - dragFrom.y) * shown;
                redraw();
            }
        };
        view.onpointerup = () => {
            dragFrom = null;
        };
        view.onwheel = (event) => {
            event.preventDefault();
            const wanted = Number(zoom.value) * Math.exp(-event.deltaY * kCropWheelRate);
            zoom.value = String(Math.max(1, Math.min(kCropMaxZoom, wanted)));
            redraw();
        };
        zoom.oninput = redraw;
        const turn = (way, label) => {
            const button = node("button", "btn btn-quiet crop-turn", way < 0 ? "\u21ba" : "\u21bb");
            button.type = "button";
            button.setAttribute("aria-label", label);
            button.onclick = () => {
                turns = (turns + way + kTurns) % kTurns;
                [shiftX, shiftY] = way < 0 ? [shiftY, -shiftX] : [-shiftY, shiftX];
                redraw();
            };
            return button;
        };
        const tools = node("div", "crop-tools");
        tools.append(turn(-1, t("Rotate left")), zoom, turn(1, t("Rotate right")));
        const footer = node("p", "form-footer");
        const cancel = node("button", "btn btn-quiet", t("Cancel"));
        cancel.type = "button";
        const apply = node("button", "btn", t("Apply"));
        apply.type = "button";
        let result = null;
        cancel.onclick = () => sheet.close();
        apply.onclick = () => {
            const out = document.createElement("canvas");
            out.width = kAvatarSide;
            out.height = kAvatarSide;
            paint(out, kAvatarSide);
            result = out.toDataURL("image/jpeg", kAvatarQuality).split(",")[1];
            sheet.close();
        };
        sheet.onclose = () => {
            sheet.remove();
            resolve(result);
        };
        footer.append(cancel, apply);
        sheet.append(view, tools, footer);
        document.body.append(sheet);
        sheet.showModal();
        redraw();
    });
}

function avatarBlock(account) {
    const block = node("div", "block");
    block.append(node("p", "block-title", t("Avatar")));
    const row = node("div", "avatar-row");
    const shown = node("img", "avatar-picture");
    shown.alt = "";
    const empty = node("span", "avatar-picture is-empty");
    const said = node("p", "hint");
    const pick = node("input");
    pick.type = "file";
    pick.accept = "image/png,image/jpeg";
    pick.hidden = true;
    const choose = node("button", "btn btn-quiet", t("Choose a picture"));
    choose.type = "button";
    choose.onclick = () => pick.click();
    const drop = node("button", "btn btn-quiet btn-danger-quiet", t("Remove"));
    drop.type = "button";
    const reload = () => {
        shown.hidden = true;
        empty.hidden = false;
        drop.hidden = true;
        shown.src = base() + "/avatar?at=" + Date.now();
    };
    shown.onload = () => {
        shown.hidden = false;
        empty.hidden = true;
        drop.hidden = false;
    };
    pick.onchange = async () => {
        const file = pick.files[0];
        pick.value = "";
        if (!file) {
            return;
        }
        said.textContent = "";
        try {
            const data = await cropAvatar(await pictureFrom(file));
            if (data) {
                await call("POST", base() + "/avatar", {data});
                reload();
            }
        } catch (error) {
            showError(said, error);
        }
    };
    drop.onclick = async () => {
        said.textContent = "";
        try {
            await call("DELETE", base() + "/avatar");
            reload();
        } catch (error) {
            showError(said, error);
        }
    };
    reload();
    row.append(shown, empty, choose, drop, pick);
    block.append(row, said);
    return block;
}

async function viewPublic() {
    const view = node("section", "view");
    const title = node("h1", "view-title", t("Publicity"));
    const draw = (state) => {
        view.replaceChildren(title);
        const card = state.card;
        const top = node("article", "panel-box");
        const showing = node("label", "check check-lead");
        const shown = node("input");
        shown.type = "checkbox";
        shown.checked = state.listed;
        showing.append(shown, node("span", null, t("Show in search")));
        const said = node("p", "hint");
        shown.onchange = async () => {
            said.textContent = "";
            try {
                draw(await call("POST", base() + "/catalog", {listed: shown.checked}));
            } catch (error) {
                shown.checked = !shown.checked;
                showError(said, error);
            }
        };
        top.append(showing, node("p", "hint",
            t("Anyone can find the name, the description, the invite link and the aliases")), said);
        view.append(top);

        const nextTry = card ? card.nextTryAt * kMsPerSecond : 0;
        const current = node("article", "panel-box");
        current.append(node("p", "block-title", t("Card in the catalog")));
        let stateText = "";
        if (card && card.leaving) {
            stateText = t("Being removed from search");
        } else if (card && card.removed && !state.listed) {
            stateText = t("Removed from search");
        } else if (state.listed && card && card.issuedAt > 0 && !card.removed) {
            stateText = card.expired ? t("Not shown in search now")
                : !card.changed ? t("Published on %1 catalog nodes", String(card.takenBy))
                    : card.note || nextTry > Date.now() || card.refreshAt * kMsPerSecond <= Date.now()
                        ? t("The changes are not in search yet")
                        : t("The changes go to search after %1", when(card.refreshAt * kMsPerSecond));
        } else if (state.listed && (!card || card.note || card.miningBytes > 0)) {
            stateText = t("Not published yet");
        } else if (state.listed) {
            const due = Math.max(nextTry, card.refreshAt * kMsPerSecond);
            stateText = Date.now() < due ? t("Will be published after %1", when(due))
                : t("Being published...");
        }
        if (stateText) {
            current.append(node("p", "hint", stateText));
        }
        if (card && card.issuedAt > 0 && !card.removed && !card.leaving) {
            const aliases = state.aliases.filter((alias) => alias.shown).map((alias) => kAliasSigil + alias.alias);
            current.append(facts([
                [t("Last published"), when(card.issuedAt * kMsPerSecond)],
                [t("Name"), state.name],
                [t("Description"), state.about],
                [t("Aliases"), aliases.length > 0 ? aliases.join(" ") : t("No alias")],
            ], false));
        }
        if (card && card.miningBytes > 0) {
            current.append(node("p", "hint", t("Proof-Of-Work: %1, mining since %2",
                String(card.miningBytes), when(card.miningSince * kMsPerSecond))));
        } else if (card && card.powBytes > 0) {
            current.append(node("p", "hint",
                t("Proof-Of-Work: %1", String(card.powBytes))));
        }
        if (card && card.note) {
            current.append(node("p", "hint", card.noNodeAnswered ? t("No catalog node answered")
                : t("The catalog did not take the card")));
            if (Date.now() < nextTry) {
                current.append(node("p", "hint", t("Next attempt after %1", when(nextTry))));
            }
        }
        const refreshed = node("p", "hint");
        const footer = node("p", "form-footer");
        const update = node("button", "btn", t("Update"));
        const waitUntil = card ? card.refreshAt * kMsPerSecond : 0;
        update.disabled = !state.listed || !card || card.removed || card.leaving || card.issuedAt === 0
            || Date.now() < waitUntil;
        if (state.listed && card && card.issuedAt > 0 && !card.changed && Date.now() < waitUntil) {
            refreshed.textContent = t("Next update after %1", when(waitUntil));
        }
        update.onclick = async () => {
            update.disabled = true;
            try {
                draw(await call("POST", base() + "/catalog", {refresh: true}));
            } catch (error) {
                showError(refreshed, error);
            }
        };
        footer.append(update);
        current.append(footer, refreshed);
        view.append(current);

        const picks = node("article", "panel-box");
        picks.append(node("p", "block-title", t("Aliases in the card")));
        picks.append(node("p", "hint",
            t("Aliases that point to this account. At most %1 go into the card.", String(state.aliasLimit))));
        if (state.aliases.length === 0) {
            picks.append(node("p", "empty", t("No alias points to this account")));
        }
        const picked = node("p", "hint");
        for (const alias of state.aliases) {
            const line = node("label", "check");
            const box = node("input");
            box.type = "checkbox";
            box.checked = alias.shown;
            box.onchange = async () => {
                picked.textContent = "";
                try {
                    draw(await call("POST", base() + "/catalog", {alias: alias.alias, shown: box.checked}));
                } catch (error) {
                    box.checked = !box.checked;
                    showError(picked, error);
                }
            };
            line.append(box, node("span", null, kAliasSigil + alias.alias));
            picks.append(line);
        }
        picks.append(picked);
        view.append(picks);
    };
    const refresh = async () => {
        if (!view.isConnected) {
            return;
        }
        try {
            draw(await call("GET", base() + "/catalog"));
        } finally {
            setTimeout(refresh, kCatalogPollMs);
        }
    };
    draw(await call("GET", base() + "/catalog"));
    setTimeout(refresh, kCatalogPollMs);
    return view;
}

function statusBlock(account) {
    const block = node("div", "block");
    block.append(node("p", "block-title", t("Description")));
    const words = node("textarea", "field");
    words.value = account.statusText || "";
    words.placeholder = t("Seen by the contacts");
    const count = node("p", "hint");
    const said = node("p", "hint");
    const countChars = () => {
        count.textContent = Array.from(words.value.trim()).length + "/" + account.statusMaxChars;
    };
    words.oninput = countChars;
    countChars();
    const footer = node("p", "form-footer");
    const save = node("button", "btn", t("Save"));
    save.type = "button";
    save.onclick = async () => {
        said.textContent = "";
        try {
            const answer = await call("POST", base(), {action: "set-status", status: words.value.trim()});
            words.value = answer.statusText;
            countChars();
            said.textContent = t("Saved");
        } catch (error) {
            showError(said, error);
        }
    };
    footer.append(save);
    block.append(words, count, footer, said);
    return block;
}

function exportCard(account) {
    const move = node("article", "panel-box");
    move.append(node("p", "block-title", t("Back up this account")));
    const bundlePassword = node("input", "field");
    bundlePassword.type = "password";
    if (account.kind === "group") {
        move.append(node("p", "notice is-warning",
            t("Members, posts and group settings are not in the backup")));
    }
    move.append(node("label", "field-label", t("Password for the backup")), bundlePassword);
    const wrote = node("p", "hint");
    const exportFooter = node("p", "form-footer");
    const run = node("button", "btn", t("Export"));
    run.onclick = async () => {
        wrote.textContent = "";
        try {
            const answer = await fetch(base() + "/export", {
                method: "POST",
                headers: {"Content-Type": "application/json"},
                body: JSON.stringify({bundlePassphrase: bundlePassword.value}),
            });
            if (!answer.ok) {
                throw new Error((await answer.json()).error || answer.statusText);
            }
            const link = document.createElement("a");
            link.href = URL.createObjectURL(await answer.blob());
            const named = /filename="([^"]+)"/.exec(
                answer.headers.get("Content-Disposition") || "");
            link.download = named ? named[1] : "bazarish.bazarish";
            link.click();
            URL.revokeObjectURL(link.href);
            wrote.textContent = t("Downloaded");
        } catch (error) {
            showError(wrote, error);
        }
    };
    exportFooter.append(run);
    move.append(exportFooter, wrote);
    return move;
}

function storageCard(account) {
    const card = node("article", "panel-box");
    card.append(node("p", "block-title", t("Database")));
    const size = node("p", "hint");
    const said = node("p", "hint");
    const keeping = node("label", "check check-lead");
    const keeps = node("input");
    keeps.type = "checkbox";
    keeps.checked = account.history;
    keeping.append(keeps, node("span", null, t("Keep the history")));
    const without = node("p", "hint");
    const describe = () => {
        without.textContent = keeps.checked ? "" : (account.kind === "group"
            ? t("The group will keep only a buffer of the latest posts, without keeping history for good")
            : t("The bot will not keep chats"));
    };
    describe();
    keeps.onchange = async () => {
        if (!keeps.checked && !window.confirm(t("Stored history is deleted. Continue?"))) {
            keeps.checked = true;
            return;
        }
        said.textContent = "";
        try {
            await call("POST", base(), {action: "history", keeps: keeps.checked});
        } catch (error) {
            keeps.checked = !keeps.checked;
            showError(said, error);
        }
        describe();
    };
    card.append(keeping, without);
    const show = (storage) => {
        size.textContent = bytesText(storage.fileBytes);
    };
    const footer = node("p", "form-footer");
    const compact = node("button", "btn btn-quiet", t("Compact"));
    compact.onclick = async () => {
        compact.disabled = true;
        said.textContent = t("Compacting...");
        try {
            show(await call("POST", base() + "/storage/compact"));
            said.textContent = t("Compacted");
        } catch (error) {
            showError(said, error);
        }
        compact.disabled = false;
    };
    call("GET", base() + "/storage").then(show, (error) => {
        showError(size, error);
    });
    footer.append(compact);
    card.append(size, footer, said);
    return card;
}

function switchOffCard() {
    const card = node("article", "panel-box");
    card.append(node("p", "block-title", t("Switch off")));
    card.append(node("p", "hint", t("The account stops answering, and its I2P address goes down")));
    const said = node("p", "hint");
    const footer = node("p", "form-footer");
    const off = node("button", "btn btn-quiet", t("Switch off"));
    off.onclick = async () => {
        if (!confirmed(t("Switch off"), t("The account stops answering, and its I2P address goes down"))) {
            return;
        }
        off.disabled = true;
        try {
            await call("POST", base(), {action: "disable"});
            await drawSidebar();
            go(accountId, "overview");
        } catch (error) {
            showError(said, error);
            off.disabled = false;
        }
    };
    footer.append(off);
    card.append(footer, said);
    return card;
}

function linkLine(link) {
    const line = node("p", "link-state");
    line.append(node("span", "dot " + (link.online ? "is-up" : "is-down")));
    line.append(node("span", null, !link.running ? t("Router stopped")
        : (link.online ? t("Online in I2P") : t("No link to I2P"))));
    return line;
}

async function drawLink() {
    const held = el("linkState");
    try {
        held.replaceChildren(linkLine(await ask("GET", "/ui/link")));
    } catch (error) {
        showError(held, error);
    }
}

function removeCard() {
    const card = node("article", "panel-box");
    card.append(node("p", "block-title", t("Remove this account")));
    card.append(node("p", "hint",
        t("Closes the account and deletes its file, mailbox, conversations and tokens. To keep the account, export it first.")));
    const said = node("p", "hint");
    const footer = node("p", "form-footer");
    const drop = node("button", "btn btn-danger", t("Remove"));
    drop.onclick = async () => {
        if (!window.confirm(t("Delete the account?"))) {
            return;
        }
        try {
            await call("DELETE", base());
            accountId = null;
            await drawSidebar();
            go(null, "add");
        } catch (error) {
            showError(said, error);
        }
    };
    footer.append(drop);
    card.append(footer, said);
    return card;
}

function transportCard(settings) {
    const transport = node("article", "panel-box");
    transport.append(node("p", "block-title", t("Transport")));
    transport.append(node("p", "hint",
        t("All accounts on this host use one router. An external router can be shared with other programs.")));
    const which = node("select", "field");
    for (const [value, label] of [["embedded", N_("Built-in router")],
        ["sam", N_("External router over SAM")]]) {
        const option = node("option", null, t(label));
        option.value = value;
        which.append(option);
    }
    which.value = settings.transport;
    transport.append(node("label", "field-label", t("I2P")), which);

    const samBlock = node("div", "block");
    samBlock.hidden = settings.transport !== "sam";
    const samHost = node("input", "field");
    samHost.type = "text";
    samHost.value = settings.samHost;
    const samPort = node("input", "field");
    samPort.type = "number";
    samPort.value = settings.samPort;
    samBlock.append(node("label", "field-label", t("SAM host")), samHost);
    samBlock.append(node("label", "field-label", t("SAM port")), samPort);
    transport.append(samBlock);
    which.onchange = () => { samBlock.hidden = which.value !== "sam"; };

    const privacy = node("select", "field");
    for (const [value, label] of [["minimal", N_("Minimal")], ["middle", N_("Middle")], ["max", N_("Max")]]) {
        const option = node("option", null, t(label));
        option.value = value;
        privacy.append(option);
    }
    privacy.value = settings.privacy;
    transport.append(node("label", "field-label", t("Tunnel length")), privacy);

    const saved = node("p", "hint");
    const footer = node("p", "form-footer");
    const save = node("button", "btn", t("Save"));
    save.onclick = async () => {
        try {
            await call("POST", "/ui/settings", {
                transport: which.value,
                samHost: samHost.value,
                samPort: Number(samPort.value),
                privacy: privacy.value,
            });
            saved.textContent = t("Saved. It takes effect at the next start.");
        } catch (error) {
            showError(saved, error);
        }
    };
    footer.append(save);
    transport.append(footer, saved);
    return transport;
}

async function adminsCard() {
    const box = node("article", "panel-box");
    box.append(node("p", "block-title", t("Administrators")));
    const list = node("ul", "facts");
    const said = node("p", "hint");
    const draw = async () => {
        said.textContent = "";
        let answer = null;
        try {
            answer = await call("GET", "/ui/admins");
        } catch (error) {
            showError(said, error);
            return;
        }
        list.replaceChildren();
        for (const fingerprint of answer.admins) {
            const row = node("li");
            const held = node("b");
            held.append(node("span", "fact-value",
                fingerprint === answer.you ? t("%1 (you)", fingerprint) : fingerprint));
            row.append(held);
            if (fingerprint !== answer.you) {
                const drop = node("button", "link-action is-danger", t("Remove"));
                drop.type = "button";
                drop.onclick = async () => {
                    if (!confirm(t("Remove this administrator?"))) {
                        return;
                    }
                    try {
                        await call("DELETE", "/ui/admins/" + encodeURIComponent(fingerprint));
                        await draw();
                    } catch (error) {
                        showError(said, error);
                    }
                };
                row.append(drop);
            }
            list.append(row);
        }
    };
    box.append(list);

    const invited = node("div");
    const footer = node("p", "form-footer");
    const invite = node("button", "btn", t("Invite an administrator"));
    invite.type = "button";
    invite.onclick = async () => {
        said.textContent = "";
        try {
            const made = await call("POST", "/ui/admins/invites", {});
            const minutes = Math.round((made.expiresAt * 1000 - Date.now()) / kMsPerMinute);
            invited.replaceChildren(
                node("p", "hint", t("The link works once, for %1 min", minutes)),
                node("pre", "copy", made.link));
            const qr = node("button", "btn btn-quiet btn-copy", t("QR code"));
            qr.type = "button";
            qr.onclick = () => showQr("data:image/svg+xml;charset=utf-8," + encodeURIComponent(made.qr));
            invited.append(qr);
            decorateCopies(invited);
        } catch (error) {
            showError(said, error);
        }
    };
    footer.append(invite);
    box.append(footer, invited, said);
    await draw();
    return box;
}

function transitLine(settings) {
    const line = node("label", "check");
    const transit = node("input");
    transit.type = "checkbox";
    transit.checked = settings.transit;
    const said = node("span", "hint");
    line.append(transit, node("span", null, t("Transit tunnels")), said);
    transit.onchange = async () => {
        said.textContent = "";
        try {
            await call("POST", "/ui/settings", {transit: transit.checked});
            said.textContent = t("Saved. It takes effect at the next start.");
        } catch (error) {
            transit.checked = !transit.checked;
            showError(said, error);
        }
    };
    return line;
}

function segmented(options, value) {
    const group = node("div", "segmented");
    group.setAttribute("role", "radiogroup");
    let chosen = value;
    const buttons = options.map(([key, label, note]) => {
        const button = node("button", "segment" + (key === value ? " is-on" : ""));
        button.type = "button";
        button.setAttribute("role", "radio");
        button.setAttribute("aria-checked", key === value ? "true" : "false");
        button.append(node("span", "segment-label", t(label)));
        if (note) {
            button.append(node("span", "segment-note", t(note)));
        }
        button.onclick = () => {
            chosen = key;
            for (const other of buttons) {
                const on = other === button;
                other.classList.toggle("is-on", on);
                other.setAttribute("aria-checked", on ? "true" : "false");
            }
        };
        group.append(button);
        return button;
    });
    return {element: group, value: () => chosen};
}

function tally(pairs) {
    const line = node("dl", "tally");
    for (const [label, value] of pairs) {
        const item = node("div", "tally-item");
        item.append(node("dt", null, label), node("dd", null, String(value)));
        line.append(item);
    }
    return line;
}

function shortFingerprint(fingerprint) {
    return fingerprint.slice(0, kShortFingerprintChars) + "...";
}

async function viewGroup() {
    const state = await call("GET", base() + "/group");
    const config = state.config;
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Group")));
    view.append(tally([
        [t("Members"), state.states.member || 0],
        [t("Waiting for approval"), state.requests],
        [t("Blocked"), state.states.banned || 0],
    ]));

    const box = node("article", "panel-box");
    box.append(node("p", "block-title", t("Who writes")));
    const kind = segmented([
        ["group", N_("Group"), N_("Every member posts")],
        ["channel", N_("Channel"), N_("Administrators post, members read")],
    ], config.kind);
    box.append(kind.element);

    box.append(node("p", "block-title", t("Joining")));
    const joining = segmented([
        ["open", N_("Open"), N_("Anyone with the invite")],
        ["approval", N_("With approval"), N_("An administrator approves each member")],
    ], config.joinMode);
    box.append(joining.element);

    const history = node("input", "field field-narrow");
    history.type = "number";
    history.min = "0";
    history.value = String(config.historySize);
    box.append(node("label", "field-label", t("History for new members")), history);
    box.append(node("p", "hint", t("Posts a member receives on joining")));

    const contactLine = node("label", "check");
    const contacts = node("input");
    contacts.type = "checkbox";
    contacts.checked = config.contactRequests;
    contactLine.append(contacts, node("span", null, t("Members may ask an author for contact")));
    box.append(contactLine);

    const timer = node("select", "field field-narrow");
    for (const [seconds, label] of kGroupTimers) {
        const option = node("option", null, t(label));
        option.value = String(seconds);
        timer.append(option);
    }
    timer.value = String(config.timer);
    box.append(node("label", "field-label", t("Auto-delete")), timer);
    box.append(node("p", "hint", t("Members' devices delete each message this long after it is sent or read")));

    const botLanguage = node("select", "field field-narrow");
    for (const [code, name] of kLanguages) {
        const option = node("option", null, name);
        option.value = code;
        option.lang = code;
        botLanguage.append(option);
    }
    botLanguage.value = config.language;
    box.append(node("label", "field-label", t("Language of the bot's messages")), botLanguage);

    const said = node("p", "hint");
    const footer = node("p", "form-footer");
    const save = node("button", "btn", t("Save"));
    save.onclick = async () => {
        save.disabled = true;
        said.textContent = "";
        try {
            await call("POST", base() + "/group", {
                kind: kind.value(),
                joinMode: joining.value(),
                historySize: Number(history.value),
                contactRequests: contacts.checked,
                language: botLanguage.value,
                timer: Number(timer.value),
            });
            said.textContent = t("Saved");
        } catch (error) {
            showError(said, error);
        }
        save.disabled = false;
    };
    footer.append(save);
    box.append(footer, said);
    view.append(box);
    return view;
}

function inFilter(member, filter) {
    if (filter === "all") {
        return true;
    }
    if (filter === "admin") {
        return member.admin;
    }
    if (filter === "offline") {
        return member.offlineSince > 0;
    }
    return member.state === filter;
}

function memberMatches(member) {
    if (!inFilter(member, memberFilter)) {
        return false;
    }
    const asked = memberQuery.trim().toLowerCase();
    return !asked || member.name.toLowerCase().includes(asked)
        || member.fingerprint.includes(asked);
}

const kSvgSpace = "http://www.w3.org/2000/svg";
const kMenuIconSize = 24;
const kMenuDotRadius = 2;
const kMenuDots = [5, 12, 19];

function rowMenu() {
    const box = node("details", "row-menu");
    const toggle = node("summary", "row-menu-toggle");
    toggle.setAttribute("aria-label", t("Actions"));
    toggle.title = t("Actions");
    const dots = document.createElementNS(kSvgSpace, "svg");
    dots.setAttribute("viewBox", `0 0 ${kMenuIconSize} ${kMenuIconSize}`);
    dots.setAttribute("aria-hidden", "true");
    for (const x of kMenuDots) {
        const dot = document.createElementNS(kSvgSpace, "circle");
        dot.setAttribute("cx", String(x));
        dot.setAttribute("cy", String(kMenuIconSize / 2));
        dot.setAttribute("r", String(kMenuDotRadius));
        dots.append(dot);
    }
    toggle.append(dots);
    const list = node("div", "row-menu-list");
    box.append(toggle, list);
    box.addEventListener("toggle", () => {
        if (!box.open) {
            return;
        }
        for (const other of document.querySelectorAll(".row-menu[open]")) {
            if (other !== box) {
                other.open = false;
            }
        }
    });
    return {box, list};
}

function closeRowMenus(except) {
    for (const open of document.querySelectorAll(".row-menu[open]")) {
        if (!except || !open.contains(except)) {
            open.open = false;
        }
    }
}

document.addEventListener("click", (event) => closeRowMenus(event.target));
document.addEventListener("keydown", (event) => {
    if (event.key === "Escape") {
        closeRowMenus(null);
    }
});

function memberRow(member, refresh) {
    const row = node("div", "row is-static");
    const keys = node("span", "row-keys");
    keys.append(node("span", "row-key", member.name || t("no name yet")));
    const fingerprint = node("span", "row-dest", shortFingerprint(member.fingerprint));
    fingerprint.dataset.copy = member.fingerprint;
    keys.append(fingerprint);
    const tags = node("span", "row-tags");
    if (member.admin) {
        tags.append(node("span", "tag is-key", t("administrator")));
    }
    const stateClass = {pending: " is-pending", banned: " is-banned"}[member.state];
    if (member.state !== "member") {
        tags.append(node("span", "tag" + (stateClass || ""), t(kStateLabels[member.state])));
    }
    if (member.offlineSince > 0) {
        tags.append(node("span", "tag is-pending", offlineFor(Date.now() - member.offlineSince)));
    }
    if (member.joinedAt) {
        tags.append(node("span", "row-dest", new Date(member.joinedAt).toLocaleDateString()));
    }
    const menu = rowMenu();
    const act = (label, action, danger, ask) => {
        const button = node("button", "row-menu-item" + (danger ? " is-danger" : ""), t(label));
        button.type = "button";
        button.onclick = async () => {
            menu.box.open = false;
            if (ask && !window.confirm(ask)) {
                return;
            }
            button.disabled = true;
            try {
                await call("POST", base() + "/group/members",
                    {fingerprint: member.fingerprint, action});
                await refresh();
            } catch (error) {
                button.disabled = false;
                button.title = error.message;
                menu.box.open = true;
            }
        };
        menu.list.append(button);
    };
    if (member.state === "member") {
        act(member.admin ? N_("Remove administrator") : N_("Make administrator"),
            member.admin ? "unadmin" : "admin", false);
        act(member.contactable ? N_("Refuse contact requests") : N_("Accept contact requests"),
            member.contactable ? "uncontactable" : "contactable", false);
        if (!member.admin) {
            act(N_("Exclude"), "exclude", true, t("Exclude %1?", member.name) + "\n\n" + t("They can join again"));
        }
    } else if (member.state === "banned") {
        act(N_("Unblock"), "unblock", false);
    } else {
        act(N_("Block"), "block", true, t("Block %1? Returning will not be possible.", member.name));
    }
    row.append(keys, tags, menu.box);
    return row;
}

async function viewMembers() {
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Members")));
    const toolbar = node("div", "toolbar");
    const search = node("input", "field search");
    search.type = "search";
    search.placeholder = t("Name or fingerprint");
    search.value = memberQuery;
    const filters = node("div", "filters");
    toolbar.append(search, filters);
    const rows = node("div", "rows");
    view.append(toolbar, rows);

    let members = [];
    const draw = () => {
        filters.textContent = "";
        for (const [key, label] of kMemberFilters) {
            const count = members.filter((member) => inFilter(member, key)).length;
            const chip = node("button", "chip" + (memberFilter === key ? " is-on" : ""),
                t(label) + " " + count);
            chip.type = "button";
            chip.setAttribute("aria-pressed", memberFilter === key ? "true" : "false");
            chip.onclick = () => {
                memberFilter = key;
                draw();
            };
            filters.append(chip);
        }
        rows.textContent = "";
        const shown = members.filter(memberMatches);
        if (members.length === 0) {
            rows.append(node("p", "empty", t("Nobody has joined yet")));
        } else if (shown.length === 0) {
            rows.append(node("p", "empty", t("Nobody matches")));
        }
        for (const member of shown) {
            rows.append(memberRow(member, refresh));
        }
        decorateCopies(rows);
    };
    const refresh = async () => {
        members = (await call("GET", base() + "/group/members"))
            .filter((member) => member.state !== "left");
        members.sort((a, b) => (b.admin - a.admin) || a.name.localeCompare(b.name));
        draw();
    };
    search.oninput = () => {
        memberQuery = search.value;
        draw();
    };
    await refresh();
    return view;
}

function gigabytes(bytes) {
    return Math.round(bytes / kBytesPerGigabyte * kQuotaStepsPerGigabyte) / kQuotaStepsPerGigabyte;
}

async function viewSeeder() {
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Seeder")));
    let state = await call("GET", base() + "/seeder");
    const said = node("p", "hint");

    const numberField = (value, step) => {
        const field = node("input", "field field-narrow");
        field.type = "number";
        field.min = "0";
        field.step = step;
        field.value = String(value);
        return field;
    };
    const quotaStep = String(1 / kQuotaStepsPerGigabyte);
    const bytesOfGigabytes = (field) => Math.round(Number(field.value) * kBytesPerGigabyte);

    const openDefaults = () => {
        const autoLine = node("label", "check");
        const autoAccept = node("input");
        autoAccept.type = "checkbox";
        autoAccept.checked = state.config.autoAccept;
        autoLine.append(autoAccept, node("span", null, t("Serve new users without approval")));
        const quota = numberField(gigabytes(state.config.defaultQuota), quotaStep);
        const fileLimit = numberField(state.config.defaultFileLimit, "1");
        formSheet(t("New users"), [autoLine, node("label", "field-label", t("Quota for a new user, GB")), quota,
            node("label", "field-label", t("File limit for a new user")), fileLimit], async () => {
            await call("POST", base() + "/seeder", {autoAccept: autoAccept.checked,
                defaultQuota: bytesOfGigabytes(quota), defaultFileLimit: fileLimit.valueAsNumber});
            await refresh();
        });
    };
    const openLimits = (user, name) => {
        const quota = numberField(gigabytes(user.quota), quotaStep);
        const fileLimit = numberField(user.fileLimit, "1");
        formSheet(name, [node("label", "field-label", t("Quota, GB")), quota,
            node("label", "field-label", t("File limit")), fileLimit], async () => {
            await call("POST", base() + "/seeder/users", {fingerprint: user.fingerprint,
                quota: bytesOfGigabytes(quota), fileLimit: fileLimit.valueAsNumber});
            await refresh();
        });
    };

    const title = node("div", "section-head");
    const defaults = iconButton("gear", t("New users"));
    defaults.onclick = openDefaults;
    title.append(node("p", "block-title", t("Users")), defaults);
    const rows = node("div", "rows");
    const users = node("section", "stack-section");
    users.append(title, rows, said);
    view.append(users);

    const act = async (button, body) => {
        button.disabled = true;
        said.textContent = "";
        try {
            await call("POST", base() + "/seeder/users", body);
        } catch (error) {
            showError(said, error);
        }
        await refresh();
    };
    const refresh = async () => {
        state = await call("GET", base() + "/seeder");
        rows.textContent = "";
        if (state.users.length === 0) {
            rows.append(node("p", "empty", t("Nobody uses this seeder yet")));
        }
        for (const user of state.users) {
            const name = names[user.fingerprint] || shortFingerprint(user.fingerprint);
            const row = node("div", "row is-static");
            const keys = node("span", "row-keys");
            const shown = node("span", "row-key", name);
            shown.dataset.copy = user.fingerprint;
            keys.append(shown, node("span", "row-intro", t(kSeederServices[user.service] || user.service) + " · "
                + bytesText(user.used) + "/" + bytesText(user.quota)));
            const actions = node("span", "row-actions");
            const serve = node("button", "btn btn-small" + (user.service === "active" ? " btn-quiet" : ""),
                t(user.service === "active" ? "Suspend" : "Serve"));
            serve.type = "button";
            serve.onclick = () => act(serve, {fingerprint: user.fingerprint,
                service: user.service === "active" ? "suspended" : "active"});
            const limits = iconButton("gear", t("Limits"));
            limits.onclick = () => openLimits(user, name);
            const remove = iconButton("trash", t("Remove"));
            remove.classList.add("is-danger");
            remove.onclick = async () => {
                if (!window.confirm(t("Remove %1?", name))) {
                    return;
                }
                remove.disabled = true;
                said.textContent = "";
                try {
                    await call("DELETE", base() + "/seeder/users/" + encodeURIComponent(user.fingerprint));
                } catch (error) {
                    showError(said, error);
                }
                await refresh();
            };
            actions.append(serve, limits, remove);
            row.append(keys, actions);
            rows.append(row);
        }
        decorateCopies(rows);
    };
    await refresh();
    return view;
}

const kIconPaths = {
    gear: "M18.5 9.5L21.4 10L21.4 14L18.5 14.5L18.4 14.8L20.1 17.2L17.2 20.1L14.8 18.4L14.5 18.5L14 21.4L10 21.4"
        + "L9.5 18.5L9.2 18.4L6.8 20.1L3.9 17.2L5.6 14.8L5.5 14.5L2.6 14L2.6 10L5.5 9.5L5.6 9.2L3.9 6.8L6.8 3.9L9.2 5.6"
        + "L9.5 5.5L10 2.6L14 2.6L14.5 5.5L14.8 5.6L17.2 3.9L20.1 6.8L18.4 9.2ZM15.1 12A3.1 3.1 0 1 0 8.9 12"
        + "A3.1 3.1 0 1 0 15.1 12Z",
    trash: "M5 7H19M10 7V5H14V7M7 7L8 20H16L17 7M10 11V17M14 11V17",
};

function iconButton(kind, label) {
    const button = node("button", "icon-btn");
    button.type = "button";
    button.title = label;
    button.setAttribute("aria-label", label);
    const picture = document.createElementNS(kSvgSpace, "svg");
    picture.classList.add("is-" + kind);
    picture.setAttribute("viewBox", `0 0 ${kMenuIconSize} ${kMenuIconSize}`);
    picture.setAttribute("aria-hidden", "true");
    const path = document.createElementNS(kSvgSpace, "path");
    path.setAttribute("d", kIconPaths[kind]);
    picture.append(path);
    button.append(picture);
    return button;
}

function formSheet(title, fields, save) {
    const sheet = node("dialog", "form-sheet");
    const failure = node("p", "hint");
    const cancel = node("button", "btn btn-quiet", t("Cancel"));
    cancel.type = "button";
    cancel.onclick = () => sheet.close();
    const done = node("button", "btn", t("Save"));
    done.type = "button";
    done.onclick = async () => {
        done.disabled = true;
        failure.textContent = "";
        try {
            await save();
            sheet.close();
        } catch (error) {
            showError(failure, error);
            done.disabled = false;
        }
    };
    const footer = node("p", "form-footer");
    footer.append(cancel, done);
    sheet.onclose = () => sheet.remove();
    sheet.append(node("p", "block-title", title), ...fields, footer, failure);
    document.body.append(sheet);
    sheet.showModal();
}

async function viewRequests() {
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Requests")));
    const state = await call("GET", base() + "/group");
    const rows = node("div", "rows");
    view.append(rows);
    const refresh = async () => {
        const asked = await call("GET", base() + "/group/requests");
        rows.textContent = "";
        if (asked.length === 0) {
            rows.append(node("p", "empty", state.config.joinMode === "open"
                ? t("Joining is open")
                : t("Nobody is waiting")));
        }
        for (const request of asked) {
            const row = node("div", "row is-static");
            const keys = node("span", "row-keys");
            keys.append(node("span", "row-key", request.name));
            const fingerprint = node("span", "row-dest", shortFingerprint(request.fingerprint));
            fingerprint.dataset.copy = request.fingerprint;
            keys.append(fingerprint);
            if (request.intro) {
                keys.append(node("span", "row-intro", request.intro));
            }
            const tags = node("span", "row-tags");
            tags.append(node("span", "row-dest", when(request.at)));
            const actions = node("span", "row-actions");
            for (const [label, allow, style] of [[N_("Allow"), true, "btn"],
                [N_("Decline"), false, "btn btn-quiet"]]) {
                const button = node("button", style + " btn-small", t(label));
                button.type = "button";
                button.onclick = async () => {
                    button.disabled = true;
                    await call("POST", base() + "/group/requests", {number: request.number, allow});
                    await refresh();
                };
                actions.append(button);
            }
            row.append(keys, tags, actions);
            rows.append(row);
        }
        decorateCopies(rows);
    };
    await refresh();
    return view;
}

function postBody(post) {
    if (post.type === "image") {
        return t("Picture");
    }
    if (post.type === "audio") {
        return t("Voice message");
    }
    return post.text;
}

async function viewPosts() {
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("Posts")));
    const host = accounts.find((account) => account.id === accountId);
    const hostName = host ? host.name : "";

    const box = node("article", "panel-box");
    const words = node("textarea", "field post-words");
    words.placeholder = t("**bold** *italic* ~~strikethrough~~ ```code```");
    const previewTitle = node("p", "block-title", t("Preview"));
    const preview = node("article", "post is-preview");
    const said = node("p", "hint");
    const footer = node("p", "form-footer");
    const publish = node("button", "btn", t("Publish"));
    publish.type = "button";
    const redraw = () => {
        const text = words.value.trim();
        previewTitle.hidden = !text;
        preview.hidden = !text;
        publish.disabled = !text;
        window.bazarishMarkup.draw(preview, text, t("Contact"));
    };
    words.oninput = redraw;
    redraw();
    footer.append(publish, said);
    box.append(words, previewTitle, preview, footer);
    view.append(box);

    const list = node("div", "posts");
    view.append(list);
    publish.onclick = async () => {
        publish.disabled = true;
        said.textContent = "";
        try {
            await call("POST", base() + "/group/posts", {text: words.value.trim()});
            words.value = "";
            redraw();
            await refresh();
        } catch (error) {
            showError(said, error);
            publish.disabled = false;
        }
    };
    const refresh = async () => {
        const posts = await call("GET", base() + "/group/posts?limit=" + kPostsPage);
        list.textContent = "";
        if (posts.length === 0) {
            list.append(node("p", "empty", t("No posts yet")));
        }
        for (const post of posts) {
            const item = node("article", "post" + (post.deleted ? " is-deleted" : ""));
            const head = node("header", "post-head");
            head.append(node("span", "post-author",
                post.fromHost ? hostName : post.authorName || t("no name yet")));
            head.append(node("time", "post-time", when(post.sentAt)));
            if (post.edited) {
                head.append(node("span", "tag", t("edited")));
            }
            if (post.deleted) {
                head.append(node("span", "tag is-banned", t("deleted")));
            }
            item.append(head);
            const body = node("div", "post-body" + (post.type === "text" ? "" : " is-media"));
            if (post.type === "text") {
                window.bazarishMarkup.draw(body, post.text, t("Contact"));
            } else {
                body.textContent = postBody(post);
            }
            item.append(body);
            const foot = node("footer", "post-foot");
            const reactions = node("span", "reactions");
            for (const [emoji, count] of Object.entries(post.reactions)) {
                reactions.append(node("span", "reaction", emoji + " " + count));
            }
            foot.append(reactions);
            if (!post.deleted) {
                const drop = node("button", "btn btn-small btn-quiet btn-danger-quiet", t("Delete"));
                drop.type = "button";
                drop.onclick = async () => {
                    if (!window.confirm(t("Delete this post for every member?"))) {
                        return;
                    }
                    drop.disabled = true;
                    await call("DELETE", base() + "/group/posts/" + encodeURIComponent(post.id));
                    await refresh();
                };
                foot.append(drop);
            }
            item.append(foot);
            list.append(item);
        }
    };
    await refresh();
    return view;
}

const kUploadChunkBytes = 1024 * 1024;
const kBytesStep = 1024;
const kByteUnits = [N_("%1 B"), N_("%1 KiB"), N_("%1 MiB"), N_("%1 GiB")];

function bytesText(bytes) {
    let value = bytes;
    let unit = 0;
    while (value >= kBytesStep && unit < kByteUnits.length - 1) {
        value /= kBytesStep;
        ++unit;
    }
    return t(kByteUnits[unit], unit === 0 ? value : value.toFixed(1));
}

const kSecondsPerMinute = 60;
const kSecondsPerHour = 60 * kSecondsPerMinute;
const kSecondsPerDay = 24 * kSecondsPerHour;
// The auto-delete choices of common's kChatTimerChoices.
const kTimerWeekDays = 7;
const kTimerMonthDays = 30;
const kGroupTimers = [
    [0, N_("Off")],
    [kSecondsPerHour, N_("1 hour")],
    [kSecondsPerDay, N_("1 day")],
    [kTimerWeekDays * kSecondsPerDay, N_("7 days")],
    [kTimerMonthDays * kSecondsPerDay, N_("30 days")],
];

function uptimeText(seconds) {
    const days = Math.floor(seconds / kSecondsPerDay);
    const hours = Math.floor(seconds % kSecondsPerDay / kSecondsPerHour);
    const minutes = Math.floor(seconds % kSecondsPerHour / kSecondsPerMinute);
    return days > 0 ? t("%1 d %2 h", days, hours) : t("%1 h %2 min", hours, minutes);
}

async function viewSystem() {
    const [system, settings] = await Promise.all([call("GET", "/ui/system"),
        call("GET", "/ui/settings")]);
    const view = node("section", "view");
    view.append(node("h1", "view-title", t("System")));

    const router = node("article", "panel-box");
    router.append(node("p", "block-title", system.transport === "sam"
        ? t("External router over SAM") : t("Built-in router")));
    router.append(linkLine(system.router));
    const routed = [[t("Destinations ready / all"),
        system.router.readyDestinations + " / " + system.router.destinations]];
    if (system.router.counted) {
        const links = system.router.connections;
        routed.push([t("Tunnels in / out"),
            system.router.inboundTunnels + " / " + system.router.outboundTunnels]);
        routed.push([t("Transit tunnels"), String(system.router.transitTunnels)]);
        routed.push([t("Known routers / floodfills"),
            system.router.knownRouters + " / " + system.router.floodfills]);
        routed.push([t("Connections"), Object.keys(links).length === 0
            ? "0" : Object.entries(links).map(([kind, count]) => kind + " " + count).join(", ")]);
    }
    router.append(facts(routed, false));
    if (system.transport !== "sam") {
        router.append(transitLine(settings));
    }
    view.append(router);

    const service = node("article", "panel-box");
    service.append(node("p", "block-title", t("Service")));
    service.append(facts([
        [t("Version"), system.version],
        [t("Uptime"), uptimeText(system.uptimeSeconds)],
        [t("Memory now / peak"),
            bytesText(system.memory.residentBytes) + " / " + bytesText(system.memory.peakBytes)],
        [t("Memory on the server"), bytesText(system.memory.totalBytes)],
        [t("Used on disk"), t("%1 (%2 free)", bytesText(system.disk.stateBytes),
            bytesText(system.disk.freeBytes))],
        [t("Disk on the server"), bytesText(system.disk.totalBytes)],
    ], false));
    view.append(service);

    view.append(transportCard(settings), await adminsCard(), systemRestartCard(),
        systemBackupCard());
    return view;
}

async function reloadWhenBack() {
    let wentDown = false;
    for (;;) {
        await new Promise((resume) => setTimeout(resume, kRetryMs));
        try {
            const answered = await fetch("/ui/state");
            if (wentDown && answered.ok) {
                location.reload();
                return;
            }
        } catch (error) {
            wentDown = true;
        }
    }
}

function systemRestartCard() {
    const box = node("article", "panel-box");
    box.append(node("p", "block-title", t("Restart")));
    const state = node("p", "hint");
    const footer = node("p", "form-footer");
    const restart = node("button", "btn", t("Restart"));
    restart.onclick = async () => {
        if (!confirm(t("Restart the service?"))) {
            return;
        }
        restart.disabled = true;
        let asked = null;
        try {
            asked = await fetch("/ui/system/restart", {method: "POST"});
        } catch (error) {
            asked = null;
        }
        if (asked && !asked.ok) {
            restart.disabled = false;
            state.textContent = (await asked.json()).error || asked.statusText;
            return;
        }
        state.textContent = t("Restarting...");
        await reloadWhenBack();
    };
    footer.append(restart);
    box.append(footer, state);
    return box;
}

function systemBackupCard() {
    const box = node("article", "panel-box");
    box.append(node("p", "block-title", t("Backup")));
    box.append(node("p", "hint",
        t("An archive of all service data")));
    const exportFooter = node("p", "form-footer");
    const download = node("a", "btn", t("Export"));
    download.href = "/ui/system/backup";
    download.setAttribute("download", "");
    exportFooter.append(download);
    box.append(exportFooter);

    const archive = node("input", "field");
    archive.type = "file";
    archive.accept = ".zip";
    box.append(node("label", "field-label", t("Archive to import")), archive);
    box.append(node("p", "notice is-warning",
        t("Importing replaces all service data except the administrators and the management address")));
    const state = node("p", "hint");
    const importFooter = node("p", "form-footer");
    const restore = node("button", "btn btn-danger", t("Import"));
    restore.onclick = async () => {
        const file = archive.files && archive.files[0];
        if (!file) {
            state.textContent = t("Pick the archive first");
            return;
        }
        if (!confirm(t("Replace all service data?"))) {
            return;
        }
        restore.disabled = true;
        try {
            for (let offset = 0; offset < file.size; offset += kUploadChunkBytes) {
                const piece = await file.slice(offset, offset + kUploadChunkBytes).arrayBuffer();
                const sent = await fetch("/ui/system/restore?offset=" + offset, {method: "POST",
                    headers: {"Content-Type": "application/octet-stream"}, body: piece});
                if (!sent.ok) {
                    throw new Error((await sent.json()).error || sent.statusText);
                }
                state.textContent = t("Uploading %1", progressText(offset + piece.byteLength, file.size));
            }
        } catch (error) {
            restore.disabled = false;
            showError(state, error);
            return;
        }
        let committed = null;
        try {
            committed = await fetch("/ui/system/restore/commit", {method: "POST"});
        } catch (error) {
            committed = null;
        }
        if (committed && !committed.ok) {
            restore.disabled = false;
            state.textContent = (await committed.json()).error || committed.statusText;
            return;
        }
        state.textContent = t("Restoring and restarting...");
        await reloadWhenBack();
    };
    importFooter.append(restore);
    box.append(importFooter, state);
    return box;
}

const views = {
    overview: viewOverview,
    chats: viewChats,
    contacts: viewContacts,
    aliases: viewAliases,
    publicity: viewPublic,
    sign: viewSign,
    api: viewApi,
    account: viewAccount,
    group: viewGroup,
    members: viewMembers,
    seeder: viewSeeder,
    requests: viewRequests,
    posts: viewPosts,
    add: viewAdd,
    system: viewSystem,
};

function crumbs() {
    const route = currentRoute();
    const account = accounts.find((known) => known.id === route.account);
    return account && route.view !== "overview" ? labelOf(account) : "";
}

function titleNow() {
    const {view} = currentRoute();
    if (view === "add" || view === "system") {
        return view === "add" ? t("Add account") : t("System");
    }
    return view === "overview" ? "" : [viewLabel(view), crumbs()];
}

async function render() {
    polling++;
    const mine = ++rendering;
    const drawn = await window.bazarishBusy.show(content(), language + " " + location.hash,
        accounts.length > 0 ? titleNow() : "", (page) => fill(page, () => mine !== rendering));
    if (!drawn) {
        return;
    }
    const log = document.querySelector("#thread .log");
    if (log) {
        document.querySelector("#thread .composer .field").focus();
        scrollToEnd(log);
    }
    const summary = accounts.find((account) => account.id === accountId);
    if (summary && summary.running && watched !== accountId) {
        watch(accountId);
    }
}

async function fill(page, superseded) {
    accounts = await call("GET", "/ui/accounts");
    if (superseded()) {
        return;
    }
    const route = currentRoute();
    if (route.account !== accountId) {
        accountId = route.account;
        menuOpen = true;
        peer = null;
        editing = null;
        names = {};
        lastEventId = 0;
    }
    await drawSidebar();
    if (superseded()) {
        return;
    }
    const summary = accounts.find((account) => account.id === accountId);
    const needsOpen = ["chats", "contacts", "aliases", "publicity", "sign", "api", "group", "members",
        "requests", "posts", "seeder"].includes(route.view);
    if (needsOpen && summary && !summary.running) {
        const waiting = node("section", "view");
        waiting.append(node("h1", "view-title", viewLabel(route.view)));
        waiting.append(node("p", "empty", t("The account is not open: %1", summary.status)));
        page.append(waiting);
        return;
    }
    if (summary && summary.running && summary.kind !== "group") {
        const contacts = await call("GET", base() + "/contacts");
        names = {};
        for (const contact of contacts) {
            if (contact.name) {
                names[contact.fingerprint] = contact.name;
            }
        }
    }
    const drawn = await views[route.view]();
    if (superseded()) {
        return;
    }
    page.append(drawn);
    const title = drawn.querySelector(".view-title");
    if (crumbs() && title) {
        title.prepend(node("span", "crumbs", crumbs()));
    }
    if (route.view === "chats") {
        await drawChats();
        await drawThread();
    }
    decorateCopies(page);
}

async function watch(account) {
    watched = account;
    while (watched === account) {
        try {
            const answer = await ask("GET", "/ui/accounts/" + account + "/events?since="
                + lastEventId + "&wait=" + kEventWaitSeconds);
            if (watched !== account) {
                return;
            }
            lastEventId = answer.lastEventId || lastEventId;
            if (answer.events.length > 0 && currentRoute().view === "chats") {
                await drawChats();
                await drawThread();
            }
        } catch (error) {
            await new Promise((resume) => setTimeout(resume, kRetryMs));
        }
    }
}

el("corner").append(languagePicker(render));

el("signOut").onclick = async () => {
    await call("POST", "/ui/logout");
    location.href = "/";
};

window.addEventListener("hashchange", render);
render();
drawLink();
window.setInterval(drawLink, kLinkPollMs);
call("GET", "/ui/state").then((state) => {
    el("version").textContent = state.version || "";
});
