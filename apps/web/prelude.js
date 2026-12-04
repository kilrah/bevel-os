// The browser's objects for page scripts (Node, Element, document, window, events, timers, fetch,
// XMLHttpRequest, localStorage...), built on the engine's primitives ($n, apps/web/js.c). Run once per
// page before its scripts; what it evaluates to is what js.c calls: dispatch, timers, fetchDone, ready.
(function () {
'use strict';
const g = globalThis;
const $ = g.$n;
delete g.$n;
const hide = (o, k, v) => Object.defineProperty(o, k, {value: v, writable: true, configurable: true, enumerable: false});
const def = (o, k, v) => hide(o, k, v);
const reportError = e => $.log('Uncaught ' + (e && e.stack ? e + '\n' + e.stack : String(e)));

// ================================================================ errors

class DOMException extends Error {
    constructor(message, name) { super(message || ''); this.name = name || 'Error'; }
    get code() { return 0; }
}
def(g, 'DOMException', DOMException);

// ================================================================ events

class Event {
    constructor(type, init) {
        if (arguments.length < 1) throw new TypeError('Event needs a type');
        init = init || {};
        this.type = String(type);
        this.bubbles = !!init.bubbles;
        this.cancelable = !!init.cancelable;
        this.composed = !!init.composed;
        this.defaultPrevented = false;
        this.target = null;
        this.currentTarget = null;
        this.eventPhase = 0;
        this.timeStamp = $.now();
        this.isTrusted = false;
        hide(this, '_stop', false);
        hide(this, '_now', false);
    }
    preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
    stopPropagation() { this._stop = true; }
    stopImmediatePropagation() { this._stop = this._now = true; }
    get cancelBubble() { return this._stop; }
    set cancelBubble(v) { if (v) this._stop = true; }
    get returnValue() { return !this.defaultPrevented; }
    set returnValue(v) { if (!v) this.preventDefault(); }
    get srcElement() { return this.target; }
    composedPath() { return this.target ? pathOf(this.target) : []; }
    initEvent(type, bubbles, cancelable) { this.type = String(type); this.bubbles = !!bubbles; this.cancelable = !!cancelable; }
}
Event.NONE = 0; Event.CAPTURING_PHASE = 1; Event.AT_TARGET = 2; Event.BUBBLING_PHASE = 3;
class CustomEvent extends Event {
    constructor(type, init) { super(type, init); this.detail = init && init.detail !== undefined ? init.detail : null; }
    initCustomEvent(type, b, c, detail) { this.initEvent(type, b, c); this.detail = detail; }
}
class UIEvent extends Event {
    constructor(type, init) { super(type, init); this.detail = init && init.detail || 0; this.view = g; }
}
class MouseEvent extends UIEvent {
    constructor(type, init) {
        super(type, init);
        init = init || {};
        for (const k of ['clientX', 'clientY', 'screenX', 'screenY', 'pageX', 'pageY', 'offsetX', 'offsetY', 'movementX', 'movementY', 'button', 'buttons'])
            this[k] = +init[k] || 0;
        for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey']) this[k] = !!init[k];
        this.relatedTarget = init.relatedTarget || null;
        this.x = this.clientX; this.y = this.clientY;
        this.which = this.button + 1;
    }
    getModifierState(k) { return k === 'Control' ? this.ctrlKey : k === 'Shift' ? this.shiftKey : k === 'Alt' ? this.altKey : false; }
}
class PointerEvent extends MouseEvent {
    constructor(type, init) { super(type, init); this.pointerId = 1; this.pointerType = 'mouse'; this.isPrimary = true; this.pressure = 0; }
}
class WheelEvent extends MouseEvent {
    constructor(type, init) { super(type, init); init = init || {}; this.deltaX = +init.deltaX || 0; this.deltaY = +init.deltaY || 0; this.deltaZ = 0; this.deltaMode = 0; }
}
class KeyboardEvent extends UIEvent {
    constructor(type, init) {
        super(type, init);
        init = init || {};
        this.key = init.key || '';
        this.code = init.code || '';
        this.keyCode = this.which = init.keyCode || 0;
        this.charCode = init.charCode || 0;
        this.repeat = !!init.repeat;
        this.location = 0;
        this.isComposing = false;
        for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey']) this[k] = !!init[k];
    }
    getModifierState(k) { return k === 'Control' ? this.ctrlKey : k === 'Shift' ? this.shiftKey : k === 'Alt' ? this.altKey : false; }
}
class InputEvent extends UIEvent {
    constructor(type, init) { super(type, init); init = init || {}; this.data = init.data || null; this.inputType = init.inputType || ''; this.isComposing = false; }
}
class FocusEvent extends UIEvent { constructor(type, init) { super(type, init); this.relatedTarget = init && init.relatedTarget || null; } }
class TouchEvent extends UIEvent { constructor(type, init) { super(type, init); this.touches = []; this.targetTouches = []; this.changedTouches = []; } }
class ProgressEvent extends Event {
    constructor(type, init) { super(type, init); init = init || {}; this.lengthComputable = !!init.lengthComputable; this.loaded = init.loaded || 0; this.total = init.total || 0; }
}
class ErrorEvent extends Event {
    constructor(type, init) { super(type, init); init = init || {}; this.message = init.message || ''; this.error = init.error || null; this.filename = ''; this.lineno = 0; this.colno = 0; }
}
class MessageEvent extends Event {
    constructor(type, init) { super(type, init); init = init || {}; this.data = init.data; this.origin = init.origin || ''; this.lastEventId = ''; this.source = null; this.ports = []; }
}
class CloseEvent extends Event {
    constructor(type, init) { super(type, init); init = init || {}; this.code = init.code || 0; this.reason = init.reason || ''; this.wasClean = !!init.wasClean; }
}
class HashChangeEvent extends Event {
    constructor(type, init) { super(type, init); init = init || {}; this.oldURL = init.oldURL || ''; this.newURL = init.newURL || ''; }
}
class PopStateEvent extends Event { constructor(type, init) { super(type, init); this.state = init && init.state; } }
for (const C of [Event, CustomEvent, UIEvent, MouseEvent, PointerEvent, WheelEvent, KeyboardEvent, InputEvent, FocusEvent,
                 TouchEvent, ProgressEvent, ErrorEvent, MessageEvent, CloseEvent, HashChangeEvent, PopStateEvent])
    def(g, C.name, C);

const LISTENERS = Symbol('listeners'), ON = Symbol('on');

class EventTarget {
    addEventListener(type, fn, opt) {
        if (!fn) return;
        const capture = typeof opt === 'boolean' ? opt : !!(opt && opt.capture);
        const once = !!(opt && typeof opt === 'object' && opt.once);
        let m = this[LISTENERS];
        if (!m) { m = Object.create(null); hide(this, LISTENERS, m); }
        const l = m[type] || (m[type] = []);
        if (l.some(e => e.fn === fn && e.capture === capture)) return;
        const e = {fn, capture, once};
        l.push(e);
        if (opt && typeof opt === 'object' && opt.signal) opt.signal.addEventListener('abort', () => this.removeEventListener(type, fn, capture));
    }
    removeEventListener(type, fn, opt) {
        const capture = typeof opt === 'boolean' ? opt : !!(opt && opt.capture);
        const m = this[LISTENERS], l = m && m[type];
        if (!l) return;
        const i = l.findIndex(e => e.fn === fn && e.capture === capture);
        if (i >= 0) l.splice(i, 1);
    }
    dispatchEvent(ev) {
        if (!(ev instanceof Event)) throw new TypeError('dispatchEvent needs an Event');
        ev.isTrusted = false;
        return dispatchOn(this, ev);
    }
}
def(g, 'EventTarget', EventTarget);

// the window, as an event target (the global object is not one: its methods go to this)
const win = Object.create(EventTarget.prototype);

function pathOf(t) {
    const p = [];
    if (t instanceof Node) {
        for (let n = t; n; n = $.rel(n, 0)) p.push(n);
        if (p[p.length - 1] === document) p.push(win);
    } else p.push(t);
    return p;
}

// a handler in an attribute (onclick="..."), made a function once
function attrHandler(n, type) {
    const code = $.attr(n, 'on' + type);
    if (code === null) return null;
    let cache = n[ON];
    if (!cache) { cache = Object.create(null); hide(n, ON, cache); }
    const key = '@' + type;
    if (cache[key] && cache[key].code === code) return cache[key].fn;
    let fn = null;
    try { fn = new Function('event', code); } catch (e) { reportError(e); }
    cache[key] = {code, fn};
    return fn;
}

function handlerOf(n, type) {
    let f;
    if (n === win) f = g['on' + type];
    else if (n instanceof Element || n instanceof Document) {
        const c = n[ON];
        if (c && ('on' + type) in c) f = c['on' + type];
        else if (n instanceof Element) f = attrHandler(n, type);
    } else f = n['on' + type];
    return typeof f === 'function' ? f : null;
}

function invoke(n, ev, phase) {
    ev.currentTarget = n === win ? g : n;
    const self = n === win ? g : n;
    if (phase !== 1) {
        const h = handlerOf(n, ev.type);
        if (h) {
            try { const r = h.call(self, ev); if (r === false) ev.preventDefault(); } catch (e) { reportError(e); }
            if (ev._now) return;
        }
    }
    const m = n[LISTENERS], l = m && m[ev.type];
    if (!l || !l.length) return;
    for (const e of l.slice()) {
        if (phase === 1 && !e.capture) continue;
        if (phase === 3 && e.capture) continue;
        if (e.once) { const i = l.indexOf(e); if (i >= 0) l.splice(i, 1); }
        try {
            if (typeof e.fn === 'function') e.fn.call(self, ev);
            else if (e.fn && typeof e.fn.handleEvent === 'function') e.fn.handleEvent(ev);
        } catch (x) { reportError(x); }
        if (ev._now) break;
    }
}

function dispatchOn(t, ev) {
    ev.target = t === win ? g : t;
    const p = pathOf(t);
    const outer = g.event;
    g.event = ev;                   // window.event, which old handlers read
    ev.eventPhase = 1;
    for (let i = p.length - 1; i > 0 && !ev._stop; i--) invoke(p[i], ev, 1);
    if (!ev._stop) { ev.eventPhase = 2; invoke(t, ev, 2); }
    if (ev.bubbles) {
        ev.eventPhase = 3;
        for (let i = 1; i < p.length && !ev._stop; i++) invoke(p[i], ev, 3);
    }
    ev.eventPhase = 0;
    ev.currentTarget = null;
    g.event = outer;
    return !ev.defaultPrevented;
}

function fire(t, type, bubbles, cancelable, C, init) {
    const ev = new (C || Event)(type, Object.assign({bubbles: !!bubbles, cancelable: !!cancelable}, init || {}));
    ev.isTrusted = true;
    dispatchOn(t, ev);
    return ev;
}

// ================================================================ lists

function list(a) {
    def(a, 'item', i => a[i] === undefined ? null : a[i]);
    def(a, 'namedItem', n => a.find(e => e.id === n || $.attr(e, 'name') === n) || null);
    return a;
}

const isStyleish = n => { const nm = $.name(n); return nm === 'style' || nm === 'link'; };
const toNode = n => n instanceof Node ? n : document.createTextNode(String(n));

// ================================================================ nodes

class Node extends EventTarget {
    constructor() { super(); throw new TypeError('Illegal constructor'); }
    get nodeType() { return $.type(this); }
    get nodeName() {
        const t = $.type(this);
        return t === 1 ? $.name(this).toUpperCase() : t === 3 ? '#text' : t === 8 ? '#comment' : t === 11 ? '#document-fragment' : '#document';
    }
    get parentNode() { return $.rel(this, 0); }
    get parentElement() { const p = $.rel(this, 0); return p && $.type(p) === 1 ? p : null; }
    get firstChild() { return $.rel(this, 1); }
    get lastChild() { return $.rel(this, 2); }
    get nextSibling() { return $.rel(this, 3); }
    get previousSibling() { return $.rel(this, 4); }
    get childNodes() { return list($.kids(this, false)); }
    hasChildNodes() { return !!$.rel(this, 1); }
    get textContent() { return $.type(this) === 9 ? null : $.text(this); }
    set textContent(v) {
        if ($.type(this) === 9) return;
        $.setText(this, v == null ? '' : String(v));
        if ($.type(this) === 1 && $.name(this) === 'style') $.restyle();
    }
    get nodeValue() { const t = $.type(this); return t === 3 || t === 8 ? $.text(this) : null; }
    set nodeValue(v) { const t = $.type(this); if (t === 3 || t === 8) $.setText(this, String(v)); }
    get ownerDocument() { return $.type(this) === 9 ? null : document; }
    get isConnected() { return $.contains(document, this); }
    getRootNode() { let n = this; for (let p; (p = $.rel(n, 0)); ) n = p; return n; }
    appendChild(c) {
        if (!(c instanceof Node)) throw new TypeError('appendChild needs a node');
        $.insert(this, c, null);
        if (isStyleish(c)) $.restyle();
        return c;
    }
    insertBefore(c, ref) {
        if (!(c instanceof Node)) throw new TypeError('insertBefore needs a node');
        $.insert(this, c, ref || null);
        if (isStyleish(c)) $.restyle();
        return c;
    }
    removeChild(c) {
        if (!(c instanceof Node) || $.rel(c, 0) !== this) throw new DOMException('The node to be removed is not a child of this node.', 'NotFoundError');
        $.remove(c);
        if (isStyleish(c)) $.restyle();
        return c;
    }
    replaceChild(n, o) {
        if ($.rel(o, 0) !== this) throw new DOMException('The node to be replaced is not a child of this node.', 'NotFoundError');
        if (n !== o) { $.insert(this, n, o); $.remove(o); }
        return o;
    }
    contains(o) { return !!o && o instanceof Node && $.contains(this, o); }
    cloneNode(deep) { return $.clone(this, !!deep); }
    isSameNode(o) { return this === o; }
    isEqualNode(o) { return o instanceof Node && $.html(this, true) === $.html(o, true); }
    compareDocumentPosition(o) {
        if (o === this) return 0;
        if ($.contains(this, o)) return 20;
        if ($.contains(o, this)) return 10;
        const all = $.select(document, '*', true);
        return all.indexOf(o) < all.indexOf(this) ? 2 : 4;
    }
    normalize() {}
}
Node.ELEMENT_NODE = 1; Node.TEXT_NODE = 3; Node.COMMENT_NODE = 8; Node.DOCUMENT_NODE = 9; Node.DOCUMENT_FRAGMENT_NODE = 11;
Node.DOCUMENT_POSITION_PRECEDING = 2; Node.DOCUMENT_POSITION_FOLLOWING = 4; Node.DOCUMENT_POSITION_CONTAINS = 8; Node.DOCUMENT_POSITION_CONTAINED_BY = 16;

// mixins: ChildNode, ParentNode
const childNode = {
    remove() { const p = $.rel(this, 0); if (p) { $.remove(this); if (isStyleish(this)) $.restyle(); } },
    before(...ns) { const p = $.rel(this, 0); if (p) for (const n of ns) p.insertBefore(toNode(n), this); },
    after(...ns) { const p = $.rel(this, 0); if (!p) return; const nx = $.rel(this, 3); for (const n of ns) p.insertBefore(toNode(n), nx); },
    replaceWith(...ns) { const p = $.rel(this, 0); if (!p) return; for (const n of ns) p.insertBefore(toNode(n), this); $.remove(this); },
};
const parentNode = {
    append(...ns) { for (const n of ns) this.appendChild(toNode(n)); },
    prepend(...ns) { const f = $.rel(this, 1); for (const n of ns) this.insertBefore(toNode(n), f); },
    replaceChildren(...ns) { $.setHtml(this, ''); for (const n of ns) this.appendChild(toNode(n)); },
    querySelector(s) { return $.select(this, String(s), false); },
    querySelectorAll(s) { return list($.select(this, String(s), true)); },
    getElementsByTagName(t) { return list($.by(this, 0, String(t))); },
    getElementsByClassName(c) { return list($.by(this, 1, String(c))); },
};
const elemNav = {
    get children() { return list($.kids(this, true)); },
    get childElementCount() { return $.kids(this, true).length; },
    get firstElementChild() { let c = $.rel(this, 1); while (c && $.type(c) !== 1) c = $.rel(c, 3); return c; },
    get lastElementChild() { let c = $.rel(this, 2); while (c && $.type(c) !== 1) c = $.rel(c, 4); return c; },
};
const sibNav = {
    get nextElementSibling() { let c = $.rel(this, 3); while (c && $.type(c) !== 1) c = $.rel(c, 3); return c; },
    get previousElementSibling() { let c = $.rel(this, 4); while (c && $.type(c) !== 1) c = $.rel(c, 4); return c; },
};
function mixin(C, ...ms) { for (const m of ms) Object.defineProperties(C.prototype, Object.getOwnPropertyDescriptors(m)); }

class CharacterData extends Node {
    get data() { return $.text(this); }
    set data(v) { $.setText(this, String(v)); }
    get length() { return $.text(this).length; }
    appendData(s) { this.data += s; }
    substringData(o, n) { return this.data.substr(o, n); }
}
class Text extends CharacterData {
    get wholeText() { return this.data; }
    splitText(o) {
        const d = this.data, t = document.createTextNode(d.slice(o));
        this.data = d.slice(0, o);
        const p = $.rel(this, 0);
        if (p) $.insert(p, t, $.rel(this, 3));
        return t;
    }
}
class Comment extends CharacterData {}
mixin(CharacterData, childNode, sibNav);

// ---- style="" as an object
const hyph = k => k === 'cssFloat' ? 'float' : k.startsWith('--') ? k :
    k.replace(/^(webkit|moz|ms)(?=[A-Z])/, '-$1').replace(/[A-Z]/g, c => '-' + c.toLowerCase());
function parseDecls(s) {
    const out = [];
    let i = 0, depth = 0, q = '', start = 0;
    s = s || '';
    const push = part => {
        const c = part.indexOf(':');
        if (c > 0) out.push([part.slice(0, c).trim().toLowerCase().replace(/^(--.*)$/, m => part.slice(0, c).trim()), part.slice(c + 1).trim()]);
    };
    for (; i < s.length; i++) {
        const ch = s[i];
        if (q) { if (ch === q) q = ''; }
        else if (ch === '"' || ch === "'") q = ch;
        else if (ch === '(') depth++;
        else if (ch === ')') depth--;
        else if (ch === ';' && depth <= 0) { push(s.slice(start, i)); start = i + 1; }
    }
    push(s.slice(start));
    return out;
}
function setDecl(el, name, value, prio) {
    const d = parseDecls($.attr(el, 'style'));
    const i = d.findIndex(e => e[0] === name);
    value = value == null ? '' : String(value).trim();
    if (prio === 'important' && value) value += ' !important';
    if (i >= 0) { if (value === '') d.splice(i, 1); else d[i][1] = value; }
    else if (value !== '') d.push([name, value]);
    const css = d.map(e => e[0] + ': ' + e[1] + ';').join(' ');
    if (css !== ($.attr(el, 'style') || '')) { if (css) $.setAttr(el, 'style', css); else $.delAttr(el, 'style'); }
}
function getDecl(el, name) {
    const e = parseDecls($.attr(el, 'style')).find(e => e[0] === name);
    return e ? e[1].replace(/\s*!important$/, '') : '';
}
const STYLE = Symbol('style'), DATA = Symbol('dataset');
const styleMethods = {
    setProperty(el) { return (n, v, p) => setDecl(el, String(n), v, p); },
    getPropertyValue(el) { return n => getDecl(el, String(n)); },
    getPropertyPriority(el) { return n => /!important$/.test(parseDecls($.attr(el, 'style')).find(e => e[0] === n)?.[1] || '') ? 'important' : ''; },
    removeProperty(el) { return n => { const o = getDecl(el, String(n)); setDecl(el, String(n), ''); return o; }; },
    item(el) { return i => (parseDecls($.attr(el, 'style'))[i] || [''])[0]; },
};
function styleOf(el) {
    if (el[STYLE]) return el[STYLE];
    const p = new Proxy({}, {
        get(t, k) {
            if (typeof k !== 'string') return undefined;
            if (k in styleMethods) return styleMethods[k](el);
            if (k === 'cssText') return $.attr(el, 'style') || '';
            if (k === 'length') return parseDecls($.attr(el, 'style')).length;
            if (/^\d+$/.test(k)) return (parseDecls($.attr(el, 'style'))[k] || [''])[0];
            if (k === 'parentRule') return null;
            return getDecl(el, hyph(k));
        },
        set(t, k, v) {
            if (typeof k !== 'string') return true;
            if (k === 'cssText') { if (v) $.setAttr(el, 'style', String(v)); else $.delAttr(el, 'style'); }
            else setDecl(el, hyph(k), v);
            return true;
        },
        has(t, k) { return typeof k === 'string'; },
    });
    hide(el, STYLE, p);
    return p;
}

// ---- data-* as an object
const dataName = k => 'data-' + k.replace(/[A-Z]/g, c => '-' + c.toLowerCase());
const dataKey = a => a.slice(5).replace(/-([a-z])/g, (m, c) => c.toUpperCase());
function datasetOf(el) {
    if (el[DATA]) return el[DATA];
    const keys = () => { const a = $.attrs(el), r = []; for (let i = 0; i < a.length; i += 2) if (a[i].startsWith('data-')) r.push(dataKey(a[i])); return r; };
    const p = new Proxy({}, {
        get(t, k) { if (typeof k !== 'string') return undefined; const v = $.attr(el, dataName(k)); return v === null ? undefined : v; },
        set(t, k, v) { if (typeof k === 'string') $.setAttr(el, dataName(k), String(v)); return true; },
        has(t, k) { return typeof k === 'string' && $.attr(el, dataName(k)) !== null; },
        deleteProperty(t, k) { if (typeof k === 'string') $.delAttr(el, dataName(k)); return true; },
        ownKeys() { return keys(); },
        getOwnPropertyDescriptor(t, k) {
            const v = typeof k === 'string' ? $.attr(el, dataName(k)) : null;
            return v === null ? undefined : {value: v, writable: true, enumerable: true, configurable: true};
        },
    });
    hide(el, DATA, p);
    return p;
}

// ---- class="" as a list
class DOMTokenList {
    constructor(el, attr) { hide(this, '_el', el); hide(this, '_a', attr); }
    _get() { return ($.attr(this._el, this._a) || '').split(/\s+/).filter(Boolean); }
    _set(l) { const v = l.join(' '); if (v !== ($.attr(this._el, this._a) || '')) $.setAttr(this._el, this._a, v); }
    get length() { return this._get().length; }
    get value() { return $.attr(this._el, this._a) || ''; }
    set value(v) { $.setAttr(this._el, this._a, String(v)); }
    item(i) { return this._get()[i] || null; }
    contains(t) { return this._get().includes(String(t)); }
    add(...ts) { const l = this._get(); for (const t of ts) if (!l.includes(String(t))) l.push(String(t)); this._set(l); }
    remove(...ts) { const r = ts.map(String); this._set(this._get().filter(t => !r.includes(t))); }
    toggle(t, force) {
        t = String(t);
        const has = this.contains(t), want = force === undefined ? !has : !!force;
        if (want && !has) this.add(t); else if (!want && has) this.remove(t);
        return want;
    }
    replace(a, b) { const l = this._get(), i = l.indexOf(String(a)); if (i < 0) return false; l[i] = String(b); this._set(l); return true; }
    supports() { return true; }
    forEach(f, self) { this._get().forEach((t, i) => f.call(self, t, i, this)); }
    keys() { return this._get().keys(); }
    values() { return this._get().values(); }
    entries() { return this._get().entries(); }
    [Symbol.iterator]() { return this._get()[Symbol.iterator](); }
    toString() { return this.value; }
}
def(g, 'DOMTokenList', DOMTokenList);

function domRect(x, y, w, h) {
    return {x, y, width: w, height: h, left: x, top: y, right: x + w, bottom: y + h, toJSON() { return this; }};
}

// ---- <select>'s options, as a list that can be added to and cut down
function optionsOf(sel) {
    const opts = () => $.select(sel, 'option', true);
    const api = {
        add(o, before) { sel.insertBefore(o, typeof before === 'number' ? opts()[before] || null : before || null); },
        remove(i) { const o = opts()[i]; if (o) $.remove(o); },
        item(i) { return opts()[i] || null; },
        namedItem(n) { return opts().find(o => o.id === n || $.attr(o, 'name') === n) || null; },
        get selectedIndex() { return $.selIndex(sel); },
        set selectedIndex(i) { $.setSelIndex(sel, i | 0); },
        [Symbol.iterator]() { return opts()[Symbol.iterator](); },
    };
    return new Proxy(api, {
        get(t, k) {
            if (k === 'length') return opts().length;
            if (typeof k === 'string' && /^\d+$/.test(k)) return opts()[k];
            const v = Reflect.get(t, k);
            return typeof v === 'function' ? v.bind(t) : v;
        },
        set(t, k, v) {
            if (k === 'length') { const o = opts(); for (let i = o.length - 1; i >= v; i--) $.remove(o[i]); return true; }
            if (typeof k === 'string' && /^\d+$/.test(k)) {
                const o = opts(), i = +k;
                if (v == null) { if (o[i]) $.remove(o[i]); }
                else if (o[i]) sel.replaceChild(v, o[i]);
                else sel.appendChild(v);
                return true;
            }
            return Reflect.set(t, k, v);
        },
        has(t, k) { return k === 'length' || (typeof k === 'string' && /^\d+$/.test(k) && +k < opts().length) || k in t; },
    });
}

const tagOf = el => $.name(el);
const attrOrEmpty = (el, a) => { const v = $.attr(el, a); return v === null ? '' : v; };
const boolAttr = (el, a, v) => { if (v) $.setAttr(el, a, ''); else $.delAttr(el, a); };
const KEY = {Enter: 13, Escape: 27, Backspace: 8, Tab: 9, ' ': 32, ArrowLeft: 37, ArrowUp: 38, ArrowRight: 39, ArrowDown: 40, Delete: 46, Home: 36, End: 35, PageUp: 33, PageDown: 34};

class Element extends Node {
    get tagName() { return $.name(this).toUpperCase(); }
    get localName() { return $.name(this); }
    get namespaceURI() { return 'http://www.w3.org/1999/xhtml'; }
    get prefix() { return null; }
    get id() { return attrOrEmpty(this, 'id'); }
    set id(v) { $.setAttr(this, 'id', String(v)); }
    get className() { return attrOrEmpty(this, 'class'); }
    set className(v) { $.setAttr(this, 'class', String(v)); }
    get classList() { return new DOMTokenList(this, 'class'); }
    get relList() { return new DOMTokenList(this, 'rel'); }
    getAttribute(n) { return $.attr(this, String(n).toLowerCase()); }
    getAttributeNS(ns, n) { return this.getAttribute(n); }
    setAttribute(n, v) {
        n = String(n).toLowerCase();
        $.setAttr(this, n, String(v));
        if ((n === 'rel' || n === 'href' || n === 'media') && isStyleish(this) && this.isConnected) $.restyle();
    }
    setAttributeNS(ns, n, v) { this.setAttribute(n, v); }
    removeAttribute(n) { $.delAttr(this, String(n).toLowerCase()); }
    removeAttributeNS(ns, n) { this.removeAttribute(n); }
    hasAttribute(n) { return $.attr(this, String(n).toLowerCase()) !== null; }
    hasAttributes() { return $.attrs(this).length > 0; }
    toggleAttribute(n, force) {
        const has = this.hasAttribute(n), want = force === undefined ? !has : !!force;
        if (want !== has) boolAttr(this, String(n).toLowerCase(), want);
        return want;
    }
    getAttributeNames() { const a = $.attrs(this), r = []; for (let i = 0; i < a.length; i += 2) r.push(a[i]); return r; }
    get attributes() {
        const a = $.attrs(this), r = [];
        for (let i = 0; i < a.length; i += 2) {
            const at = {name: a[i], localName: a[i], nodeName: a[i], value: a[i + 1], nodeValue: a[i + 1], specified: true};
            r.push(at);
            if (!(a[i] in r)) def(r, a[i], at);         // attributes.max, as well as attributes[0]
        }
        def(r, 'getNamedItem', n => r.find(x => x.name === String(n).toLowerCase()) || null);
        def(r, 'item', i => r[i] || null);
        return r;
    }
    get innerHTML() { return $.html(this, false); }
    set innerHTML(v) {
        v = v == null ? '' : String(v);
        $.setHtml(this, v);
        if ($.name(this) === 'style' || /<(style|link)/i.test(v)) $.restyle();
    }
    get outerHTML() { return $.html(this, true); }
    set outerHTML(v) { if ($.rel(this, 0)) { $.adjacent(this, 0, String(v)); $.remove(this); } }
    insertAdjacentHTML(where, html) {
        const w = {beforebegin: 0, afterbegin: 1, beforeend: 2, afterend: 3}[String(where).toLowerCase()];
        if (w === undefined) throw new DOMException('insertAdjacentHTML: ' + where, 'SyntaxError');
        $.adjacent(this, w, String(html));
        if (/<(style|link)/i.test(html)) $.restyle();
    }
    insertAdjacentElement(where, el) {
        const p = $.rel(this, 0);
        switch (String(where).toLowerCase()) {
        case 'beforebegin': if (p) p.insertBefore(el, this); break;
        case 'afterbegin': this.insertBefore(el, $.rel(this, 1)); break;
        case 'beforeend': this.appendChild(el); break;
        case 'afterend': if (p) p.insertBefore(el, $.rel(this, 3)); break;
        default: return null;
        }
        return el;
    }
    insertAdjacentText(where, t) { this.insertAdjacentElement(where, document.createTextNode(String(t))); }
    get innerText() { return $.text(this); }
    set innerText(v) { this.textContent = v; }
    get outerText() { return $.text(this); }
    matches(s) { return $.matches(this, String(s)); }
    webkitMatchesSelector(s) { return this.matches(s); }
    closest(s) {
        s = String(s);
        for (let e = this; e && $.type(e) === 1; e = $.rel(e, 0)) if ($.matches(e, s)) return e;
        return null;
    }
    get style() { return styleOf(this); }
    set style(v) { if (v) $.setAttr(this, 'style', String(v)); else $.delAttr(this, 'style'); }
    get dataset() { return datasetOf(this); }

    // where it is
    getBoundingClientRect() {
        const r = $.rect(this), v = $.view();
        return r ? domRect(r[0] - v[0], r[1] - v[1], r[2], r[3]) : domRect(0, 0, 0, 0);
    }
    getClientRects() { const r = $.rect(this); return r ? [this.getBoundingClientRect()] : []; }
    _isRoot() { return this === document.documentElement || this === document.body; }
    get offsetWidth() { const r = $.rect(this); return r ? r[2] : 0; }
    get offsetHeight() { const r = $.rect(this); return r ? r[3] : 0; }
    get offsetParent() { return this === document.body ? null : this.parentElement || null; }
    get offsetTop() { const r = $.rect(this), p = this.offsetParent, pr = p && $.rect(p); return r ? r[1] - (pr ? pr[1] : 0) : 0; }
    get offsetLeft() { const r = $.rect(this), p = this.offsetParent, pr = p && $.rect(p); return r ? r[0] - (pr ? pr[0] : 0) : 0; }
    get clientWidth() { if (this._isRoot()) return $.view()[2]; const s = $.scroll(this); if (s) return s[4]; const r = $.rect(this); return r ? r[2] : 0; }
    get clientHeight() { if (this === document.documentElement) return $.view()[3]; const s = $.scroll(this); if (s) return s[5]; const r = $.rect(this); return r ? r[3] : 0; }
    get clientTop() { return 0; }
    get clientLeft() { return 0; }
    get scrollWidth() { if (this._isRoot()) return Math.max($.view()[4], $.view()[2]); const s = $.scroll(this); return s ? s[2] : this.offsetWidth; }
    get scrollHeight() { if (this._isRoot()) return Math.max($.view()[5], $.view()[3]); const s = $.scroll(this); return s ? s[3] : this.offsetHeight; }
    get scrollTop() { if (this._isRoot()) return $.view()[1]; const s = $.scroll(this); return s ? s[1] : 0; }
    set scrollTop(v) { if (this._isRoot()) $.scrollTo($.view()[0], +v || 0); else { const s = $.scroll(this); if (s) $.setScroll(this, s[0], +v || 0); } }
    get scrollLeft() { if (this._isRoot()) return $.view()[0]; const s = $.scroll(this); return s ? s[0] : 0; }
    set scrollLeft(v) { if (this._isRoot()) $.scrollTo(+v || 0, $.view()[1]); else { const s = $.scroll(this); if (s) $.setScroll(this, +v || 0, s[1]); } }
    scrollTo(x, y) {
        if (this._isRoot()) { g.scrollTo(x, y); return; }
        const s = $.scroll(this);
        if (!s) return;
        if (x && typeof x === 'object') { y = x.top; x = x.left; }
        $.setScroll(this, x === undefined ? s[0] : +x || 0, y === undefined ? s[1] : +y || 0);
    }
    scroll(x, y) { this.scrollTo(x, y); }
    scrollBy(x, y) {
        if (this._isRoot()) { g.scrollBy(x, y); return; }
        const s = $.scroll(this);
        if (!s) return;
        if (x && typeof x === 'object') { y = x.top; x = x.left; }
        $.setScroll(this, s[0] + (+x || 0), s[1] + (+y || 0));
    }
    scrollIntoView(arg) {
        const block = arg && typeof arg === 'object' ? arg.block : arg === false ? 'end' : 'start';
        $.intoView(this, block === 'center' ? 1 : block === 'end' ? 2 : block === 'nearest' ? 3 : 0);
        const r = $.rect(this), v = $.view();
        if (!r) return;
        let y = r[1];
        if (block === 'center') y -= (v[3] - r[3]) / 2;
        else if (block === 'end') y -= v[3] - r[3];
        else if (block === 'nearest') { if (r[1] >= v[1] && r[1] + r[3] <= v[1] + v[3]) return; if (r[1] > v[1]) y -= v[3] - r[3]; }
        $.scrollTo(v[0], Math.max(0, Math.round(y)));
    }
    focus() {
        if ($.active() === this) return;
        const old = $.active();
        $.focus(this);
        if (old && old !== document.body) fire(old, 'blur', false, false, FocusEvent);
        fire(this, 'focus', false, false, FocusEvent);
    }
    blur() { if ($.active() === this) { $.focus(null); fire(this, 'blur', false, false, FocusEvent); } }
    click() {
        const tag = $.name(this), t = this.type;
        const toggles = tag === 'input' && (t === 'checkbox' || t === 'radio');
        const was = toggles ? this.checked : false;
        if (toggles && !(t === 'radio' && was)) this.checked = !was;
        const ev = fire(this, 'click', true, true, MouseEvent);
        if (ev.defaultPrevented) { if (toggles) this.checked = was; return; }
        if (toggles) { if (this.checked !== was) { fire(this, 'input', true, false, InputEvent); fire(this, 'change', true); } }
        else if (tag === 'a' && this.hasAttribute('href')) follow(this.href);
        else if ((tag === 'button' || tag === 'input') && t === 'submit' && this.form) this.form.requestSubmit(this);
        else if (tag === 'label') { const c = this.control; if (c && c !== this) c.click(); }
    }

    // forms (on every element: the ones that have no such thing answer from their attributes)
    get value() { return $.value(this); }
    set value(v) { $.setValue(this, v == null ? '' : String(v)); }
    get defaultValue() { return tagOf(this) === 'textarea' ? $.text(this) : attrOrEmpty(this, 'value'); }
    set defaultValue(v) { if (tagOf(this) === 'textarea') this.textContent = v; else $.setAttr(this, 'value', String(v)); }
    get valueAsNumber() { const n = parseFloat(this.value); return isNaN(n) ? NaN : n; }
    set valueAsNumber(v) { this.value = String(v); }
    get checked() { return $.checked(this); }
    set checked(v) { $.setChecked(this, !!v); }
    get defaultChecked() { return this.hasAttribute('checked'); }
    set defaultChecked(v) { boolAttr(this, 'checked', v); }
    get selected() { return $.checked(this); }
    set selected(v) {
        const s = this.closest('select');
        if (!s) { boolAttr(this, 'selected', v); return; }
        const i = $.select(s, 'option', true).indexOf(this);
        if (v && i >= 0) $.setSelIndex(s, i);
    }
    get defaultSelected() { return this.hasAttribute('selected'); }
    get index() { const s = this.closest('select'); return s ? $.select(s, 'option', true).indexOf(this) : 0; }
    get text() { return tagOf(this) === 'a' || tagOf(this) === 'option' || tagOf(this) === 'script' || tagOf(this) === 'title' ? $.text(this) : undefined; }
    set text(v) { this.textContent = v; }
    get label() { return $.attr(this, 'label') ?? $.text(this); }
    get selectedIndex() { return $.selIndex(this); }
    set selectedIndex(i) { $.setSelIndex(this, i | 0); }
    get options() { return tagOf(this) === 'select' || tagOf(this) === 'datalist' ? optionsOf(this) : undefined; }
    get selectedOptions() { const i = $.selIndex(this), o = $.select(this, 'option', true); return list(i >= 0 && o[i] ? [o[i]] : []); }
    get length() {
        const t = tagOf(this);
        return t === 'select' ? $.select(this, 'option', true).length : t === 'form' ? this.elements.length : undefined;
    }
    add(o, before) { if (tagOf(this) === 'select') optionsOf(this).add(o, before); }
    get type() {
        const t = tagOf(this), a = $.attr(this, 'type');
        if (t === 'input') return a ? a.toLowerCase() : 'text';
        if (t === 'button') return a ? a.toLowerCase() : 'submit';
        if (t === 'select') return this.hasAttribute('multiple') ? 'select-multiple' : 'select-one';
        if (t === 'textarea') return 'textarea';
        return a || '';
    }
    set type(v) { $.setAttr(this, 'type', String(v)); }
    get name() { return attrOrEmpty(this, 'name'); }
    set name(v) { $.setAttr(this, 'name', String(v)); }
    get form() { const f = $.attr(this, 'form'); return f ? document.getElementById(f) : this.closest('form'); }
    get elements() {
        const e = list($.select(this, 'input,select,textarea,button,fieldset,output,object', true));
        for (const x of e) { const n = $.attr(x, 'name') || $.attr(x, 'id'); if (n && !(n in e)) def(e, n, x); }
        return e;
    }
    get labels() { return list(this.id ? $.select(document, 'label[for="' + this.id + '"]', true) : []); }
    get control() { const f = $.attr(this, 'for'); return f ? document.getElementById(f) : $.select(this, 'input,select,textarea,button', false); }
    get validity() { return {valid: true, valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: false}; }
    get validationMessage() { return ''; }
    get willValidate() { return false; }
    checkValidity() { return true; }
    reportValidity() { return true; }
    setCustomValidity() {}
    select() {}
    setSelectionRange() {}
    get selectionStart() { return this.value.length; }
    get selectionEnd() { return this.value.length; }
    submit() {
        if (tagOf(this) !== 'form') return;
        const body = new URLSearchParams();
        for (const x of this.elements) {
            const n = $.attr(x, 'name'), t = x.type;
            if (!n || x.disabled || t === 'submit' || t === 'button' || t === 'reset' || t === 'file' || tagOf(x) === 'button' || tagOf(x) === 'fieldset') continue;
            if ((t === 'checkbox' || t === 'radio') && !x.checked) continue;
            body.append(n, x.value);
        }
        if (this._submitter && $.attr(this._submitter, 'name')) body.append($.attr(this._submitter, 'name'), this._submitter.value);
        const action = $.attr(this, 'action') || $.url(), post = (this.method || 'get') === 'post';
        if (post) $.navigate(action, 'POST', body.toString());
        else $.navigate(action.replace(/\?.*$/, '') + '?' + body.toString());
    }
    requestSubmit(submitter) {
        if (tagOf(this) !== 'form') return;
        const ev = fire(this, 'submit', true, true);
        ev.submitter = submitter || null;
        if (!ev.defaultPrevented) { this._submitter = submitter; this.submit(); this._submitter = null; }
    }
    reset() { fire(this, 'reset', true, true); }
    get method() { const m = ($.attr(this, 'method') || '').toLowerCase(); return m === 'post' || m === 'dialog' ? m : 'get'; }
    set method(v) { $.setAttr(this, 'method', String(v)); }
    get action() { return $.resolve($.attr(this, 'action') || ''); }
    set action(v) { $.setAttr(this, 'action', String(v)); }
    get href() { const h = $.attr(this, 'href'); return h === null ? '' : $.resolve(h); }
    set href(v) { $.setAttr(this, 'href', String(v)); if (isStyleish(this) && this.isConnected) $.restyle(); }
    get src() { const s = $.attr(this, 'src'); return s === null ? '' : $.resolve(s); }
    set src(v) {
        $.setAttr(this, 'src', String(v));
        // a picture "loads" (the page engine fetches it when it is laid out)
        if (tagOf(this) === 'img') setTimeout(() => fire(this, 'load'), 0);
    }
    get complete() { return true; }
    get naturalWidth() { return this.offsetWidth; }
    get naturalHeight() { return this.offsetHeight; }
    get hash() { const h = $.attr(this, 'href') || ''; const i = h.indexOf('#'); return i >= 0 ? h.slice(i) : ''; }
    get pathname() { return new URL(this.href || $.url()).pathname; }
    get hostname() { return new URL(this.href || $.url()).hostname; }
    get disabled() { return this.hasAttribute('disabled'); }
    set disabled(v) { boolAttr(this, 'disabled', v); }
    get readOnly() { return this.hasAttribute('readonly'); }
    set readOnly(v) { boolAttr(this, 'readonly', v); }
    get required() { return this.hasAttribute('required'); }
    set required(v) { boolAttr(this, 'required', v); }
    get multiple() { return this.hasAttribute('multiple'); }
    get hidden() { return this.hasAttribute('hidden'); }
    set hidden(v) { boolAttr(this, 'hidden', v); }
    get open() { return this.hasAttribute('open'); }
    set open(v) { boolAttr(this, 'open', v); }
    get htmlFor() { return attrOrEmpty(this, 'for'); }
    set htmlFor(v) { $.setAttr(this, 'for', String(v)); }
    get tabIndex() { const t = $.attr(this, 'tabindex'); return t === null ? -1 : t | 0; }
    set tabIndex(v) { $.setAttr(this, 'tabindex', String(v)); }
    get isContentEditable() { return false; }
    get contentEditable() { return 'inherit'; }
    showModal() { boolAttr(this, 'open', true); }
    show() { boolAttr(this, 'open', true); }
    close() { if (tagOf(this) === 'dialog') { boolAttr(this, 'open', false); fire(this, 'close'); } }
    get content() { if (tagOf(this) !== 'template') return undefined; const f = document.createDocumentFragment(); $.adjacent(f, 2, $.html(this, false)); return f; }
    get sheet() { return isStyleish(this) ? {cssRules: [], insertRule() { return 0; }, deleteRule() {}} : undefined; }
    animate() { return {finished: Promise.resolve(), cancel() {}, play() {}, pause() {}, onfinish: null}; }
    getAnimations() { return []; }
    attachShadow() { throw new DOMException('Shadow DOM is not supported', 'NotSupportedError'); }
    getContext() { return null; }
    toDataURL() { return 'data:,'; }
    play() { return Promise.reject(new DOMException('No media', 'NotSupportedError')); }
    pause() {}
    get title() { return attrOrEmpty(this, 'title'); }
    set title(v) { $.setAttr(this, 'title', String(v)); }
    get lang() { return attrOrEmpty(this, 'lang'); }
    get dir() { return attrOrEmpty(this, 'dir'); }
    get alt() { return attrOrEmpty(this, 'alt'); }
    set alt(v) { $.setAttr(this, 'alt', String(v)); }
    get placeholder() { return attrOrEmpty(this, 'placeholder'); }
    set placeholder(v) { $.setAttr(this, 'placeholder', String(v)); }
    get min() { return attrOrEmpty(this, 'min'); }
    set min(v) { $.setAttr(this, 'min', String(v)); }
    get max() { return attrOrEmpty(this, 'max'); }
    set max(v) { $.setAttr(this, 'max', String(v)); }
    get step() { return attrOrEmpty(this, 'step'); }
    set step(v) { $.setAttr(this, 'step', String(v)); }
    get maxLength() { const v = $.attr(this, 'maxlength'); return v === null ? -1 : v | 0; }
    set maxLength(v) { $.setAttr(this, 'maxlength', String(v)); }
    get size() { return ($.attr(this, 'size') | 0) || 20; }
    get target() { return attrOrEmpty(this, 'target'); }
    get rel() { return attrOrEmpty(this, 'rel'); }
    set rel(v) { $.setAttr(this, 'rel', String(v)); }
    get media() { return attrOrEmpty(this, 'media'); }
    get colSpan() { return ($.attr(this, 'colspan') | 0) || 1; }
    set colSpan(v) { $.setAttr(this, 'colspan', String(v)); }
    get rowSpan() { return ($.attr(this, 'rowspan') | 0) || 1; }
    get rows() { return tagOf(this) === 'table' ? list($.select(this, 'tr', true)) : $.attr(this, 'rows') | 0; }
    get cells() { return list($.kids(this, true).filter(c => $.name(c) === 'td' || $.name(c) === 'th')); }
    get tBodies() { return list($.select(this, 'tbody', true)); }
    insertRow(i) {
        const t = tagOf(this) === 'table' ? (this.tBodies[0] || this) : this, r = document.createElement('tr'), rs = $.kids(t, true);
        t.insertBefore(r, i >= 0 && i < rs.length ? rs[i] : null);
        return r;
    }
    insertCell(i) { const c = document.createElement('td'), cs = this.cells; this.insertBefore(c, i >= 0 && i < cs.length ? cs[i] : null); return c; }
    deleteRow(i) { const r = this.rows[i]; if (r) r.remove(); }
    get width() { const r = $.rect(this); return ($.attr(this, 'width') | 0) || (r ? r[2] : 0); }
    set width(v) { $.setAttr(this, 'width', String(v)); }
    get height() { const r = $.rect(this); return ($.attr(this, 'height') | 0) || (r ? r[3] : 0); }
    set height(v) { $.setAttr(this, 'height', String(v)); }
}
mixin(Element, childNode, parentNode, elemNav, sibNav);

// event handler properties: el.onclick = f (stored apart from the attribute, which they replace)
const EVENTS = ['abort', 'blur', 'change', 'click', 'close', 'contextmenu', 'dblclick', 'error', 'focus', 'focusin', 'focusout', 'input',
    'invalid', 'keydown', 'keypress', 'keyup', 'load', 'mousedown', 'mouseenter', 'mouseleave', 'mousemove', 'mouseout', 'mouseover',
    'mouseup', 'pointerdown', 'pointermove', 'pointerup', 'pointerover', 'pointerout', 'pointerenter', 'pointerleave', 'pointercancel',
    'reset', 'resize', 'scroll', 'search', 'select', 'submit', 'toggle', 'touchstart', 'touchmove', 'touchend', 'touchcancel', 'wheel',
    'animationend', 'transitionend', 'drag', 'dragstart', 'dragend', 'dragover', 'dragenter', 'dragleave', 'drop', 'paste', 'copy', 'cut'];
for (const C of [Element, Document_()]) {
    for (const e of EVENTS) {
        Object.defineProperty(C.prototype, 'on' + e, {
            get() { const c = this[ON]; if (c && ('on' + e) in c) return c['on' + e]; return this instanceof Element ? attrHandler(this, e) : null; },
            set(f) { let c = this[ON]; if (!c) { c = Object.create(null); hide(this, ON, c); } c['on' + e] = typeof f === 'function' ? f : null; },
            configurable: true,
        });
    }
}

// The document's class is made here (hoisted for the loop above)
var DocumentClass;
function Document_() {
    if (DocumentClass) return DocumentClass;
    DocumentClass = class Document extends Node {
        get documentElement() { return $.doc(1); }
        get head() { return $.doc(2); }
        get body() { return $.doc(3); }
        get scrollingElement() { return $.doc(1); }
        getElementById(id) { return $.byId(String(id)); }
        getElementsByName(n) { return list($.by(this, 2, String(n))); }
        createElement(t) { return $.create(1, String(t)); }
        createElementNS(ns, t) { return $.create(1, String(t).replace(/^.*:/, '')); }
        createTextNode(s) { return $.create(3, String(s)); }
        createComment(s) { return $.create(8, String(s)); }
        createDocumentFragment() { return $.create(11, ''); }
        createEvent(t) { const ev = new Event('_'); ev.type = ''; return ev; }
        createRange() { return {setStart() {}, setEnd() {}, selectNodeContents() {}, collapse() {}, getBoundingClientRect: () => domRect(0, 0, 0, 0),
                                createContextualFragment: h => { const f = this.createDocumentFragment(); $.adjacent(f, 2, String(h)); return f; }}; }
        importNode(n, deep) { return $.clone(n, !!deep); }
        adoptNode(n) { return n; }
        get title() { return $.title(); }
        set title(v) { $.title(String(v)); }
        get readyState() { return readyState; }
        get cookie() { return Object.entries(cookies).map(e => e[0] + '=' + e[1]).join('; '); }
        set cookie(v) { const m = /^\s*([^=;]+)=([^;]*)/.exec(String(v)); if (m) { if (/max-age=0|expires=Thu, 01 Jan 1970/i.test(v)) delete cookies[m[1].trim()]; else cookies[m[1].trim()] = m[2]; } }
        get location() { return location; }
        set location(v) { location.href = v; }
        get URL() { return $.url(); }
        get documentURI() { return $.url(); }
        get baseURI() { return $.resolve(''); }
        get domain() { return location.hostname; }
        get referrer() { return ''; }
        get activeElement() { return $.active(); }
        hasFocus() { return true; }
        get visibilityState() { return 'visible'; }
        get hidden() { return false; }
        get defaultView() { return g; }
        get characterSet() { return 'UTF-8'; }
        get charset() { return 'UTF-8'; }
        get contentType() { return 'text/html'; }
        get compatMode() { return 'CSS1Compat'; }
        get doctype() { return null; }
        get currentScript() { return $.current(); }
        get forms() { return list($.select(this, 'form', true)); }
        get images() { return list($.select(this, 'img', true)); }
        get links() { return list($.select(this, 'a[href],area[href]', true)); }
        get scripts() { return list($.select(this, 'script', true)); }
        get styleSheets() { return list($.select(this, 'style,link[rel~=stylesheet]', true).map(e => ({ownerNode: e, cssRules: [], disabled: false}))); }
        get fonts() { return {ready: Promise.resolve(), load: () => Promise.resolve([]), check: () => true, add() {}}; }
        execCommand() { return false; }
        queryCommandSupported() { return false; }
        getSelection() { return g.getSelection(); }
        elementFromPoint() { return null; }
        write(...h) { const b = this.body; if (b) $.adjacent(b, 2, h.join('')); }
        writeln(...h) { this.write(...h, '\n'); }
        open() { return this; }
        close() {}
    };
    return DocumentClass;
}
const Document = Document_();
mixin(Document, parentNode, elemNav);

class DocumentFragment extends Node {}
class Attr {}
class NodeList extends Array {}
class HTMLCollection extends Array {}
for (const C of [Node, CharacterData, Text, Comment, Element, Document, DocumentFragment, Attr, NodeList, HTMLCollection]) def(g, C.name, C);
// one class for every kind of element (instanceof works; the properties are all on Element)
for (const n of ['HTMLElement', 'HTMLDivElement', 'HTMLSpanElement', 'HTMLInputElement', 'HTMLSelectElement', 'HTMLOptionElement',
    'HTMLTextAreaElement', 'HTMLButtonElement', 'HTMLFormElement', 'HTMLAnchorElement', 'HTMLImageElement', 'HTMLCanvasElement',
    'HTMLTableElement', 'HTMLTableRowElement', 'HTMLTableCellElement', 'HTMLLabelElement', 'HTMLScriptElement', 'HTMLStyleElement',
    'HTMLLinkElement', 'HTMLBodyElement', 'HTMLHtmlElement', 'HTMLHeadElement', 'HTMLParagraphElement', 'HTMLUListElement',
    'HTMLLIElement', 'HTMLIFrameElement', 'HTMLVideoElement', 'HTMLAudioElement', 'HTMLMediaElement', 'HTMLTemplateElement',
    'HTMLDialogElement', 'HTMLDetailsElement', 'HTMLFieldSetElement', 'HTMLOutputElement', 'HTMLProgressElement', 'HTMLMeterElement',
    'HTMLUnknownElement', 'SVGElement', 'SVGSVGElement'])
    def(g, n, Element);

$.protos([Document.prototype, Element.prototype, Text.prototype, Comment.prototype]);
const document = $.doc(0);
def(g, 'document', document);
let readyState = 'loading';
const cookies = Object.create(null);

def(g, 'Image', function Image(w, h) { const i = document.createElement('img'); if (w) i.width = w; if (h) i.height = h; return i; });
def(g, 'Option', function Option(text, value, defSel, sel) {
    const o = document.createElement('option');
    if (text !== undefined) o.textContent = text;
    if (value !== undefined) o.setAttribute('value', value);
    if (defSel) o.setAttribute('selected', '');
    return o;
});

// ================================================================ the window

for (const k of ['addEventListener', 'removeEventListener', 'dispatchEvent'])
    def(g, k, function (...a) { return EventTarget.prototype[k].apply(win, a); });
for (const k of ['window', 'self', 'globalThis', 'top', 'parent', 'frames']) Object.defineProperty(g, k, {get: () => g, configurable: true});
def(g, 'opener', null);
def(g, 'frameElement', null);
def(g, 'name', '');
def(g, 'closed', false);
def(g, 'length', 0);
for (const e of EVENTS.concat(['DOMContentLoaded', 'hashchange', 'popstate', 'beforeunload', 'unload', 'message', 'online', 'offline', 'storage', 'pageshow', 'pagehide', 'visibilitychange', 'orientationchange']))
    if (!('on' + e in g)) def(g, 'on' + e, null);

const view = () => $.view();
Object.defineProperties(g, {
    innerWidth: {get: () => view()[2], configurable: true}, innerHeight: {get: () => view()[3], configurable: true},
    outerWidth: {get: () => view()[2], configurable: true}, outerHeight: {get: () => view()[3], configurable: true},
    scrollX: {get: () => view()[0], configurable: true}, scrollY: {get: () => view()[1], configurable: true},
    pageXOffset: {get: () => view()[0], configurable: true}, pageYOffset: {get: () => view()[1], configurable: true},
    screenX: {value: 0, configurable: true}, screenY: {value: 0, configurable: true},
    devicePixelRatio: {value: 1, writable: true, configurable: true},
    isSecureContext: {get: () => $.url().startsWith('https:'), configurable: true},
    origin: {get: () => location.origin, configurable: true},
});
def(g, 'scrollTo', function (x, y) { if (x && typeof x === 'object') { y = x.top; x = x.left; } const v = view(); $.scrollTo(x === undefined ? v[0] : +x || 0, y === undefined ? v[1] : +y || 0); });
def(g, 'scroll', g.scrollTo);
def(g, 'scrollBy', function (x, y) { if (x && typeof x === 'object') { y = x.top; x = x.left; } const v = view(); $.scrollTo(v[0] + (+x || 0), v[1] + (+y || 0)); });
def(g, 'screen', {get width() { return view()[2]; }, get height() { return view()[3]; }, get availWidth() { return view()[2]; },
                  get availHeight() { return view()[3]; }, colorDepth: 16, pixelDepth: 16, orientation: {type: 'landscape-primary', angle: 0, addEventListener() {}}});
def(g, 'focus', () => {});
def(g, 'blur', () => {});
def(g, 'print', () => {});
def(g, 'stop', () => {});
def(g, 'close', () => {});
def(g, 'open', (u) => { if (u) $.navigate(String(u)); return null; });
def(g, 'postMessage', () => {});
def(g, 'alert', m => { $.dialog(0, m === undefined ? '' : String(m)); });
def(g, 'confirm', m => $.dialog(1, m === undefined ? '' : String(m)));
def(g, 'prompt', (m, d) => $.dialog(2, m === undefined ? '' : String(m), d === undefined ? '' : String(d)));
def(g, 'getSelection', () => ({rangeCount: 0, removeAllRanges() {}, addRange() {}, toString: () => '', collapse() {}, getRangeAt() { return null; }}));
def(g, 'getComputedStyle', el => new Proxy({}, {
    get(t, k) {
        if (typeof k !== 'string') return undefined;
        if (k === 'getPropertyValue') return n => $.computed(el, String(n));
        if (k === 'length') return 0;
        return $.computed(el, hyph(k));
    },
}));
def(g, 'matchMedia', q => {
    q = String(q);
    const test = () => {
        const w = view()[2], h = view()[3];
        return q.split(',').some(part => {
            let ok = true;
            part.replace(/\(\s*([a-z-]+)\s*:\s*([^)]+)\)/g, (m, f, v) => {
                const n = parseFloat(v) * (/em/.test(v) ? 16 : 1);
                if (f === 'max-width') ok = ok && w <= n;
                else if (f === 'min-width') ok = ok && w >= n;
                else if (f === 'max-height') ok = ok && h <= n;
                else if (f === 'min-height') ok = ok && h >= n;
                else if (f === 'prefers-color-scheme') ok = ok && v.trim() === 'light';
                else if (f === 'orientation') ok = ok && v.trim() === (w >= h ? 'landscape' : 'portrait');
                else if (f === 'hover' || f === 'any-hover') ok = ok && v.trim() === 'hover';
                else if (f === 'pointer' || f === 'any-pointer') ok = ok && v.trim() === 'fine';
                else if (f === 'prefers-reduced-motion') ok = ok && v.trim() === 'reduce';
                return m;
            });
            if (/\bprint\b/.test(part) && !/\bscreen\b/.test(part)) ok = false;
            return ok;
        });
    };
    return {media: q, get matches() { return test(); }, onchange: null, addListener() {}, removeListener() {}, addEventListener() {}, removeEventListener() {}};
});
def(g, 'requestIdleCallback', f => setTimeout(() => f({didTimeout: false, timeRemaining: () => 10}), 1));
def(g, 'cancelIdleCallback', id => clearTimeout(id));
def(g, 'reportError', reportError);
def(g, 'structuredClone', v => v === undefined ? undefined : JSON.parse(JSON.stringify(v)));
def(g, 'customElements', {define() {}, get() { return undefined; }, whenDefined: () => Promise.resolve()});
def(g, 'CSS', {supports: () => false, escape: s => String(s).replace(/[^\w-]/g, c => '\\' + c)});
def(g, 'performance', {now: () => $.now(), timeOrigin: Date.now() - $.now(), mark() {}, measure() {}, getEntriesByType: () => [], getEntriesByName: () => []});
def(g, 'crypto', {getRandomValues(a) { for (let i = 0; i < a.length; i++) a[i] = Math.random() * 4294967296 >>> 0; return a; },
                   randomUUID: () => 'xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx'.replace(/[xy]/g, c => ((Math.random() * 16 | 0) & (c === 'x' ? 15 : 3 | 8)).toString(16))});
for (const n of ['MutationObserver', 'ResizeObserver', 'IntersectionObserver', 'PerformanceObserver'])
    def(g, n, class { constructor(cb) { this._cb = cb; } observe() {} unobserve() {} disconnect() {} takeRecords() { return []; } });

// ---- console
const fmt = a => a.map(x => {
    if (typeof x === 'string') return x;
    if (x instanceof Error) return x.stack ? x + '\n' + x.stack : String(x);
    if (x instanceof Node) return '<' + x.nodeName.toLowerCase() + (x.id ? '#' + x.id : '') + '>';
    try { const s = JSON.stringify(x); return s === undefined ? String(x) : s; } catch (e) { return String(x); }
}).join(' ');
const counts = Object.create(null), times = Object.create(null);
def(g, 'console', {
    log: (...a) => $.log(fmt(a)), info: (...a) => $.log(fmt(a)), debug: (...a) => $.log(fmt(a)),
    warn: (...a) => $.log('warning: ' + fmt(a)), error: (...a) => $.log('error: ' + fmt(a)), trace: (...a) => $.log(fmt(a)),
    dir: (...a) => $.log(fmt(a)), table: (...a) => $.log(fmt(a)), group: (...a) => a.length && $.log(fmt(a)), groupCollapsed() {}, groupEnd() {},
    assert: (c, ...a) => { if (!c) $.log('assertion failed: ' + fmt(a)); },
    count: (l = 'default') => $.log(l + ': ' + (counts[l] = (counts[l] || 0) + 1)), countReset: (l = 'default') => { counts[l] = 0; },
    time: (l = 'default') => { times[l] = $.now(); }, timeEnd: (l = 'default') => $.log(l + ': ' + ($.now() - (times[l] || 0)) + ' ms'),
    timeLog: (l = 'default') => $.log(l + ': ' + ($.now() - (times[l] || 0)) + ' ms'),
});

// ---- timers
const timers = new Map();
let timerId = 0;
function addTimer(fn, ms, args, every) {
    const id = ++timerId;
    ms = Math.max(0, +ms || 0);
    timers.set(id, {fn, at: $.now() + ms, every: every ? Math.max(4, ms) : 0, args});
    return id;
}
def(g, 'setTimeout', (fn, ms, ...args) => addTimer(fn, ms, args, false));
def(g, 'setInterval', (fn, ms, ...args) => addTimer(fn, ms, args, true));
def(g, 'clearTimeout', id => { timers.delete(id); });
def(g, 'clearInterval', id => { timers.delete(id); });
def(g, 'requestAnimationFrame', fn => addTimer(() => fn($.now()), 16, [], false));
def(g, 'cancelAnimationFrame', id => { timers.delete(id); });
def(g, 'queueMicrotask', fn => { Promise.resolve().then(fn); });

function runTimers(now) {
    // the ones due now, in order; any they set wait for the next round
    const due = [];
    for (const [id, t] of timers) if (t.at <= now) due.push([id, t]);
    due.sort((a, b) => a[1].at - b[1].at || a[0] - b[0]);
    for (const [id, t] of due) {
        if (timers.get(id) !== t) continue;         // cleared by one before it
        if (t.every) t.at = Math.max(t.at + t.every, now + 1); else timers.delete(id);
        try {
            if (typeof t.fn === 'function') t.fn.apply(g, t.args);
            else (0, eval)(String(t.fn));
        } catch (e) { reportError(e); }
    }
    let next = -1;
    const n2 = $.now();
    for (const t of timers.values()) { const d = Math.max(0, t.at - n2); if (next < 0 || d < next) next = d; }
    return Math.ceil(next);
}

// ---- addresses
function parseURL(u) {
    const m = /^([a-zA-Z][\w+.-]*:)(?:\/\/(?:([^@/?#]*)@)?([^/?#:]*)(?::(\d+))?)?([^?#]*)(\?[^#]*)?(#.*)?$/.exec(u);
    if (!m) throw new TypeError("Failed to construct 'URL': Invalid URL " + u);
    return {protocol: m[1].toLowerCase(), hostname: m[3] || '', port: m[4] || '', pathname: m[5] || (m[3] !== undefined ? '/' : ''), search: m[6] && m[6].length > 1 ? m[6] : '', hash: m[7] && m[7].length > 1 ? m[7] : ''};
}
function resolveURL(rel, base) {
    rel = String(rel).trim();
    if (/^[a-zA-Z][\w+.-]*:/.test(rel)) return rel;
    const b = parseURL(base), origin = b.protocol + '//' + b.hostname + (b.port ? ':' + b.port : '');
    if (rel.startsWith('//')) return b.protocol + rel;
    if (rel.startsWith('/')) return origin + rel;
    if (rel.startsWith('?')) return origin + b.pathname + rel;
    if (rel.startsWith('#')) return origin + b.pathname + b.search + rel;
    if (rel === '') return origin + b.pathname + b.search;
    const dir = b.pathname.replace(/[^/]*$/, '') || '/';
    const parts = (dir + rel).split('/'), out = [];
    for (const p of parts) { if (p === '..') { if (out.length > 1) out.pop(); } else if (p !== '.') out.push(p); }
    return origin + out.join('/');
}
class URLSearchParams {
    constructor(init) {
        hide(this, '_l', []);
        if (init == null) return;
        if (typeof init === 'string') {
            for (const p of init.replace(/^\?/, '').split('&')) {
                if (!p) continue;
                const i = p.indexOf('='), dec = s => { try { return decodeURIComponent(s.replace(/\+/g, ' ')); } catch (e) { return s; } };
                this._l.push(i < 0 ? [dec(p), ''] : [dec(p.slice(0, i)), dec(p.slice(i + 1))]);
            }
        } else if (Symbol.iterator in Object(init)) { for (const [k, v] of init) this._l.push([String(k), String(v)]); }
        else for (const k of Object.keys(init)) this._l.push([k, String(init[k])]);
    }
    append(k, v) { this._l.push([String(k), String(v)]); }
    delete(k) { k = String(k); hide(this, '_l', this._l.filter(e => e[0] !== k)); }
    get(k) { const e = this._l.find(e => e[0] === String(k)); return e ? e[1] : null; }
    getAll(k) { return this._l.filter(e => e[0] === String(k)).map(e => e[1]); }
    has(k) { return this._l.some(e => e[0] === String(k)); }
    set(k, v) { k = String(k); const i = this._l.findIndex(e => e[0] === k); if (i < 0) this.append(k, v); else { this._l[i][1] = String(v); hide(this, '_l', this._l.filter((e, j) => j <= i || e[0] !== k)); } }
    sort() { this._l.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0); }
    forEach(f, self) { for (const [k, v] of this._l) f.call(self, v, k, this); }
    keys() { return this._l.map(e => e[0])[Symbol.iterator](); }
    values() { return this._l.map(e => e[1])[Symbol.iterator](); }
    entries() { return this._l.map(e => [e[0], e[1]])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
    get size() { return this._l.length; }
    toString() {
        const enc = s => encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase());
        return this._l.map(e => enc(e[0]) + '=' + enc(e[1])).join('&');
    }
}
class URL {
    constructor(u, base) {
        const abs = base !== undefined ? resolveURL(u, String(base)) : String(u);
        const p = parseURL(abs);
        hide(this, '_p', p);
        hide(this, '_q', null);
    }
    get protocol() { return this._p.protocol; }
    set protocol(v) { this._p.protocol = String(v).replace(/:?$/, ':'); }
    get hostname() { return this._p.hostname; }
    set hostname(v) { this._p.hostname = String(v); }
    get port() { return this._p.port; }
    set port(v) { this._p.port = String(v); }
    get host() { return this._p.hostname + (this._p.port ? ':' + this._p.port : ''); }
    set host(v) { const [h, p] = String(v).split(':'); this._p.hostname = h; this._p.port = p || ''; }
    get origin() { return this._p.protocol + '//' + this.host; }
    get pathname() { return this._p.pathname; }
    set pathname(v) { v = String(v); this._p.pathname = v.startsWith('/') ? v : '/' + v; }
    get search() { return this._q ? (this._q.size ? '?' + this._q : '') : this._p.search; }
    set search(v) { v = String(v); this._p.search = v && !v.startsWith('?') ? '?' + v : v; this._q = null; }
    get searchParams() { if (!this._q) hide(this, '_q', new URLSearchParams(this._p.search)); return this._q; }
    get hash() { return this._p.hash; }
    set hash(v) { v = String(v); this._p.hash = v && !v.startsWith('#') ? '#' + v : v; }
    get username() { return ''; }
    get password() { return ''; }
    get href() { return this.origin + this.pathname + this.search + this.hash; }
    set href(v) { hide(this, '_p', parseURL(String(v))); this._q = null; }
    toString() { return this.href; }
    toJSON() { return this.href; }
    static createObjectURL() { return 'blob:'; }
    static revokeObjectURL() {}
    static canParse(u, b) { try { new URL(u, b); return true; } catch (e) { return false; } }
}
def(g, 'URL', URL);
def(g, 'URLSearchParams', URLSearchParams);

function follow(href) {
    if (/^javascript:/i.test(href)) { try { (0, eval)(decodeURIComponent(href.slice(11))); } catch (e) { reportError(e); } return; }
    const cur = $.url(), h = href.indexOf('#');
    if (h >= 0 && href.slice(0, h) === cur.replace(/#.*$/, '')) { location.hash = href.slice(h); return; }
    $.navigate(href);
}

let hash = '';
const location = {
    get href() { return $.url() + hash; },
    set href(v) {
        v = String(v);
        if (v.startsWith('#')) { location.hash = v; return; }
        const h = v.indexOf('#');
        follow($.resolve(v) + (h >= 0 ? v.slice(h) : ''));
    },
    get protocol() { return parseURL($.url()).protocol; },
    get host() { const p = parseURL($.url()); return p.hostname + (p.port ? ':' + p.port : ''); },
    get hostname() { return parseURL($.url()).hostname; },
    get port() { return parseURL($.url()).port; },
    get pathname() { return parseURL($.url()).pathname; },
    get search() { return parseURL($.url()).search; },
    set search(v) { v = String(v); $.navigate($.url().replace(/[?#].*$/, '') + (v && !v.startsWith('?') ? '?' : '') + v); },
    get hash() { return hash; },
    set hash(v) {
        v = String(v);
        v = v && !v.startsWith('#') ? '#' + v : v === '#' ? '' : v;
        if (v === hash) return;
        const old = location.href;
        hash = v;
        const el = v && (document.getElementById(decodeURIComponent(v.slice(1))) || $.select(document, 'a[name="' + v.slice(1).replace(/"/g, '') + '"]', false));
        if (el) el.scrollIntoView();
        setTimeout(() => fire(win, 'hashchange', false, false, HashChangeEvent, {oldURL: old, newURL: location.href}), 0);
    },
    get origin() { const p = parseURL($.url()); return p.protocol + '//' + p.hostname + (p.port ? ':' + p.port : ''); },
    assign(u) { location.href = u; },
    replace(u) { location.href = u; },
    reload() { $.navigate($.url()); },
    toString() { return location.href; },
};
hash = parseURL($.url()).hash;
Object.defineProperty(g, 'location', {get: () => location, set: v => { location.href = v; }, configurable: true});
def(g, 'history', {length: 1, state: null, scrollRestoration: 'auto',
    pushState(s, t, u) { this.state = s; if (u != null) { const r = new URL(String(u), $.url()); hash = r.hash; } },
    replaceState(s, t, u) { this.pushState(s, t, u); },
    back() {}, forward() {}, go() {}});
def(g, 'navigator', {
    userAgent: 'Mozilla/5.0 (Bevel OS; RISC-V) BevelBrowser/1.0', appName: 'Netscape', appVersion: '5.0', appCodeName: 'Mozilla',
    product: 'Gecko', vendor: '', platform: 'Bevel', language: 'en-US', languages: ['en-US', 'en'], onLine: true, cookieEnabled: true,
    hardwareConcurrency: 2, maxTouchPoints: 0, doNotTrack: null, pdfViewerEnabled: false, webdriver: false,
    clipboard: {writeText: () => Promise.reject(new DOMException('No clipboard', 'NotAllowedError')), readText: () => Promise.reject(new DOMException('No clipboard', 'NotAllowedError'))},
    sendBeacon: () => false, vibrate: () => false, javaEnabled: () => false,
    serviceWorker: undefined, mediaDevices: undefined, geolocation: undefined,
    userAgentData: {brands: [], mobile: false, platform: 'Bevel'},
});

// ---- storage
let store = null;
const loadStore = () => {
    if (!store) { try { store = JSON.parse($.storeLoad() || '{}') || {}; } catch (e) { store = {}; } }
    return store;
};
function makeStorage(persist) {
    let mem = persist ? null : Object.create(null);
    const s = () => persist ? loadStore() : mem;
    const save = () => { if (persist) $.storeSave(JSON.stringify(store)); };
    const api = {
        getItem(k) { k = String(k); const o = s(); return Object.prototype.hasOwnProperty.call(o, k) ? o[k] : null; },
        setItem(k, v) { s()[String(k)] = String(v); save(); },
        removeItem(k) { delete s()[String(k)]; save(); },
        clear() { const o = s(); for (const k of Object.keys(o)) delete o[k]; save(); },
        key(i) { return Object.keys(s())[i] ?? null; },
        get length() { return Object.keys(s()).length; },
    };
    return new Proxy(api, {
        get(t, k) { if (typeof k !== 'string' || k in t) return Reflect.get(t, k); return t.getItem(k) ?? undefined; },
        set(t, k, v) { if (typeof k === 'string' && !(k in t)) t.setItem(k, v); return true; },
        deleteProperty(t, k) { t.removeItem(k); return true; },
        has(t, k) { return k in t || (typeof k === 'string' && t.getItem(k) !== null); },
        ownKeys() { return Object.keys(s()); },
        getOwnPropertyDescriptor(t, k) { const v = t.getItem(k); return v === null ? undefined : {value: v, writable: true, enumerable: true, configurable: true}; },
    });
}
def(g, 'localStorage', makeStorage(true));
def(g, 'sessionStorage', makeStorage(false));
def(g, 'Storage', Object);

// ---- data: Blob, FormData, FileReader, text codecs, base64
const utf8 = s => unescape(encodeURIComponent(s));
const fromUtf8 = s => { try { return decodeURIComponent(escape(s)); } catch (e) { return s; } };
class Blob {
    constructor(parts, opt) {
        hide(this, '_t', (parts || []).map(p => p instanceof Blob ? p._t : ArrayBuffer.isView(p) || p instanceof ArrayBuffer ? fromUtf8(String.fromCharCode(...new Uint8Array(p.buffer || p))) : String(p)).join(''));
        this.type = opt && opt.type ? String(opt.type) : '';
    }
    get size() { return utf8(this._t).length; }
    text() { return Promise.resolve(this._t); }
    arrayBuffer() { return Promise.resolve(new TextEncoder().encode(this._t).buffer); }
    slice(a, b) { return new Blob([this._t.slice(a, b)], {type: this.type}); }
}
class File extends Blob { constructor(parts, name, opt) { super(parts, opt); this.name = String(name); this.lastModified = Date.now(); } }
class FormData {
    constructor(form) {
        hide(this, '_l', []);
        if (form && form.elements)
            for (const x of form.elements) {
                const n = $.attr(x, 'name'), t = x.type;
                if (!n || x.disabled || t === 'submit' || t === 'button' || t === 'reset' || t === 'file') continue;
                if ((t === 'checkbox' || t === 'radio') && !x.checked) continue;
                this._l.push([n, x.value]);
            }
    }
    append(k, v, name) { this._l.push([String(k), v instanceof Blob ? v : String(v), name]); }
    set(k, v, name) { this.delete(k); this.append(k, v, name); }
    delete(k) { hide(this, '_l', this._l.filter(e => e[0] !== String(k))); }
    get(k) { const e = this._l.find(e => e[0] === String(k)); return e ? e[1] : null; }
    getAll(k) { return this._l.filter(e => e[0] === String(k)).map(e => e[1]); }
    has(k) { return this._l.some(e => e[0] === String(k)); }
    forEach(f, self) { for (const [k, v] of this._l) f.call(self, v, k, this); }
    entries() { return this._l.map(e => [e[0], e[1]])[Symbol.iterator](); }
    keys() { return this._l.map(e => e[0])[Symbol.iterator](); }
    values() { return this._l.map(e => e[1])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
    // the body to send and its type: multipart when there is a file in it
    _body() {
        if (!this._l.some(e => e[1] instanceof Blob)) {
            const p = new URLSearchParams();
            for (const [k, v] of this._l) p.append(k, v);
            return [p.toString(), 'application/x-www-form-urlencoded;charset=UTF-8'];
        }
        const b = '----BevelFormBoundary' + Math.random().toString(36).slice(2);
        let s = '';
        for (const [k, v, name] of this._l) {
            s += '--' + b + '\r\nContent-Disposition: form-data; name="' + k + '"';
            if (v instanceof Blob) s += '; filename="' + (name || v.name || 'blob') + '"\r\nContent-Type: ' + (v.type || 'application/octet-stream') + '\r\n\r\n' + v._t + '\r\n';
            else s += '\r\n\r\n' + v + '\r\n';
        }
        return [s + '--' + b + '--\r\n', 'multipart/form-data; boundary=' + b];
    }
}
class FileReader extends EventTarget {
    constructor() { super(); this.readyState = 0; this.result = null; this.error = null; this.onload = this.onerror = this.onloadend = null; }
    _done(r) { setTimeout(() => { this.readyState = 2; this.result = r; fire(this, 'load', false, false, ProgressEvent); fire(this, 'loadend', false, false, ProgressEvent); }, 0); }
    readAsText(b) { this._done(b._t); }
    readAsDataURL(b) { this._done('data:' + (b.type || 'application/octet-stream') + ';base64,' + btoa(utf8(b._t))); }
    readAsArrayBuffer(b) { this._done(new TextEncoder().encode(b._t).buffer); }
    abort() {}
}
class TextEncoder {
    get encoding() { return 'utf-8'; }
    encode(s) { const u = utf8(String(s === undefined ? '' : s)), a = new Uint8Array(u.length); for (let i = 0; i < u.length; i++) a[i] = u.charCodeAt(i); return a; }
}
class TextDecoder {
    constructor(enc) { this.encoding = enc || 'utf-8'; }
    decode(b) {
        if (!b) return '';
        const a = b instanceof ArrayBuffer ? new Uint8Array(b) : new Uint8Array(b.buffer, b.byteOffset, b.byteLength);
        let s = '';
        for (let i = 0; i < a.length; i += 8192) s += String.fromCharCode.apply(null, a.subarray(i, i + 8192));
        return /^utf-?8$/i.test(this.encoding) ? fromUtf8(s) : s;
    }
}
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
def(g, 'btoa', s => {
    s = String(s);
    let o = '';
    for (let i = 0; i < s.length; i += 3) {
        const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
        if (a > 255 || b > 255 || c > 255) throw new DOMException('The string contains characters outside of the Latin1 range', 'InvalidCharacterError');
        const n = a << 16 | (b || 0) << 8 | (c || 0);
        o += B64[n >> 18 & 63] + B64[n >> 12 & 63] + (i + 1 < s.length ? B64[n >> 6 & 63] : '=') + (i + 2 < s.length ? B64[n & 63] : '=');
    }
    return o;
});
def(g, 'atob', s => {
    s = String(s).replace(/[\s=]/g, '');
    let o = '', bits = 0, n = 0;
    for (const ch of s) {
        const v = B64.indexOf(ch);
        if (v < 0) throw new DOMException('The string to be decoded is not correctly encoded.', 'InvalidCharacterError');
        n = n << 6 | v; bits += 6;
        if (bits >= 8) { bits -= 8; o += String.fromCharCode(n >> bits & 255); }
    }
    return o;
});
for (const C of [Blob, File, FormData, FileReader, TextEncoder, TextDecoder]) def(g, C.name, C);

// ================================================================ fetch, XMLHttpRequest, WebSocket

class Headers {
    constructor(init) {
        hide(this, '_m', new Map());
        if (!init) return;
        if (init instanceof Headers) init.forEach((v, k) => this.append(k, v));
        else if (Symbol.iterator in Object(init)) for (const [k, v] of init) this.append(k, v);
        else for (const k of Object.keys(init)) this.append(k, init[k]);
    }
    append(k, v) { k = String(k).toLowerCase(); const o = this._m.get(k); this._m.set(k, o === undefined ? String(v) : o + ', ' + v); }
    set(k, v) { this._m.set(String(k).toLowerCase(), String(v)); }
    get(k) { const v = this._m.get(String(k).toLowerCase()); return v === undefined ? null : v; }
    has(k) { return this._m.has(String(k).toLowerCase()); }
    delete(k) { this._m.delete(String(k).toLowerCase()); }
    forEach(f, self) { for (const [k, v] of this._m) f.call(self, v, k, this); }
    keys() { return this._m.keys(); }
    values() { return this._m.values(); }
    entries() { return this._m.entries(); }
    [Symbol.iterator]() { return this._m.entries(); }
    _str() { let s = ''; for (const [k, v] of this._m) s += k + ': ' + String(v).replace(/[\r\n]/g, ' ') + '\r\n'; return s; }
}
function headersFrom(raw, type) {
    const h = new Headers();
    for (const line of String(raw).split('\n')) { const i = line.indexOf(':'); if (i > 0) h.append(line.slice(0, i).trim(), line.slice(i + 1).trim()); }
    if (type && !h.has('content-type')) h.set('content-type', type);
    return h;
}
class Response {
    constructor(body, init) {
        init = init || {};
        hide(this, '_b', body == null ? '' : body instanceof Blob ? body._t : String(body));
        this.status = init.status === undefined ? 200 : init.status;
        this.statusText = init.statusText || '';
        this.ok = this.status >= 200 && this.status < 300;
        this.headers = init.headers instanceof Headers ? init.headers : new Headers(init.headers);
        this.url = init.url || '';
        this.type = 'basic';
        this.redirected = false;
        this.bodyUsed = false;
    }
    _take() { if (this.bodyUsed) return Promise.reject(new TypeError('Body has already been consumed.')); this.bodyUsed = true; return Promise.resolve(this._b); }
    text() { return this._take(); }
    json() { return this._take().then(t => JSON.parse(t)); }
    blob() { return this._take().then(t => new Blob([t], {type: this.headers.get('content-type') || ''})); }
    arrayBuffer() { return this._take().then(t => { const a = new Uint8Array(t.length); for (let i = 0; i < t.length; i++) a[i] = t.charCodeAt(i) & 255; return a.buffer; }); }
    formData() { return this._take().then(t => { const f = new FormData(); new URLSearchParams(t).forEach((v, k) => f.append(k, v)); return f; }); }
    clone() { return new Response(this._b, {status: this.status, statusText: this.statusText, headers: this.headers, url: this.url}); }
    get body() { return null; }
    static json(v, init) { return new Response(JSON.stringify(v), Object.assign({headers: {'content-type': 'application/json'}}, init)); }
    static error() { return new Response('', {status: 0}); }
}
class Request {
    constructor(input, init) {
        init = init || {};
        this.url = input instanceof Request ? input.url : $.resolve(String(input));
        this.method = (init.method || (input instanceof Request ? input.method : 'GET')).toUpperCase();
        this.headers = new Headers(init.headers || (input instanceof Request ? input.headers : undefined));
        hide(this, '_b', init.body !== undefined ? init.body : input instanceof Request ? input._b : null);
        this.signal = init.signal || null;
        this.credentials = 'same-origin';
        this.mode = 'cors';
    }
    clone() { return new Request(this); }
}
class AbortSignal extends EventTarget {
    constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
    throwIfAborted() { if (this.aborted) throw this.reason; }
    static timeout(ms) { const c = new AbortController(); setTimeout(() => c.abort(new DOMException('The operation timed out.', 'TimeoutError')), ms); return c.signal; }
    static abort(r) { const c = new AbortController(); c.abort(r); return c.signal; }
}
class AbortController {
    constructor() { this.signal = new AbortSignal(); }
    abort(r) {
        const s = this.signal;
        if (s.aborted) return;
        s.aborted = true;
        s.reason = r === undefined ? new DOMException('signal is aborted without reason', 'AbortError') : r;
        fire(s, 'abort');
    }
}
for (const C of [Headers, Response, Request, AbortSignal, AbortController]) def(g, C.name, C);

// what is sent: a string and, if the body chose one, its type
function bodyOf(b) {
    if (b == null) return [null, null];
    if (typeof b === 'string') return [b, 'text/plain;charset=UTF-8'];
    if (b instanceof URLSearchParams) return [b.toString(), 'application/x-www-form-urlencoded;charset=UTF-8'];
    if (b instanceof FormData) return b._body();
    if (b instanceof Blob) return [b._t, b.type || null];
    if (b instanceof ArrayBuffer || ArrayBuffer.isView(b)) return [new TextDecoder('latin1').decode(b), null];
    return [String(b), 'text/plain;charset=UTF-8'];
}

const pending = new Map();
def(g, 'fetch', function fetch(input, init) {
    const r = new Request(input, init);
    const [body, type] = bodyOf(r._b);
    if (type && !r.headers.has('content-type')) r.headers.set('content-type', type);
    return new Promise((resolve, reject) => {
        if (r.signal && r.signal.aborted) { reject(r.signal.reason); return; }
        const id = $.request(r.method, r.url, r.headers._str(), body);
        pending.set(id, {resolve, reject, url: r.url});
        if (r.signal) r.signal.addEventListener('abort', () => { if (pending.delete(id)) reject(r.signal.reason); });
    });
});

class XMLHttpRequestEventTarget extends EventTarget {}
class XMLHttpRequest extends XMLHttpRequestEventTarget {
    constructor() {
        super();
        this.readyState = 0; this.status = 0; this.statusText = ''; this.responseText = ''; this.response = ''; this.responseType = '';
        this.responseURL = ''; this.responseXML = null; this.timeout = 0; this.withCredentials = false;
        this.upload = new XMLHttpRequestEventTarget();
        for (const e of ['readystatechange', 'load', 'error', 'abort', 'loadend', 'loadstart', 'progress', 'timeout']) this['on' + e] = null;
        hide(this, '_h', new Headers()); hide(this, '_rh', new Headers()); hide(this, '_id', 0);
    }
    open(m, u) { this._m = String(m).toUpperCase(); this._u = $.resolve(String(u)); this.readyState = 1; this.status = 0; this.responseText = ''; fire(this, 'readystatechange'); }
    setRequestHeader(k, v) { this._h.append(k, v); }
    overrideMimeType() {}
    send(b) {
        const [body, type] = bodyOf(b);
        if (type && !this._h.has('content-type')) this._h.set('content-type', type);
        this._id = $.request(this._m || 'GET', this._u || $.url(), this._h._str(), this._m === 'GET' || this._m === 'HEAD' ? null : body);
        pending.set(this._id, {xhr: this});
        fire(this, 'loadstart', false, false, ProgressEvent);
        if (this.timeout > 0) setTimeout(() => { if (pending.delete(this._id)) { this.readyState = 4; fire(this, 'readystatechange'); fire(this, 'timeout', false, false, ProgressEvent); fire(this, 'loadend', false, false, ProgressEvent); } }, this.timeout);
    }
    abort() { if (pending.delete(this._id)) { this.readyState = 0; fire(this, 'abort', false, false, ProgressEvent); fire(this, 'loadend', false, false, ProgressEvent); } }
    getResponseHeader(k) { return this._rh.get(k); }
    getAllResponseHeaders() { return this._rh._str(); }
    _done(status, type, headers, body) {
        this.status = status > 0 ? status : 0;
        hide(this, '_rh', headersFrom(headers, type));
        this.responseURL = this._u;
        this.responseText = status > 0 ? body : '';
        if (this.responseType === 'json') { try { this.response = JSON.parse(body); } catch (e) { this.response = null; } }
        else if (this.responseType === 'arraybuffer') this.response = new TextEncoder().encode(body).buffer;
        else if (this.responseType === 'blob') this.response = new Blob([body], {type});
        else this.response = this.responseText;
        this.readyState = 2; fire(this, 'readystatechange');
        this.readyState = 4; fire(this, 'readystatechange');
        const n = {lengthComputable: true, loaded: body.length, total: body.length};
        fire(this, status > 0 ? 'load' : 'error', false, false, ProgressEvent, n);
        fire(this, 'loadend', false, false, ProgressEvent, n);
    }
}
XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1; XMLHttpRequest.HEADERS_RECEIVED = 2; XMLHttpRequest.LOADING = 3; XMLHttpRequest.DONE = 4;
def(g, 'XMLHttpRequest', XMLHttpRequest);

// No WebSockets yet: each fails as a connection would, so pages fall back to plain requests
class WebSocket extends EventTarget {
    constructor(url) {
        super();
        this.url = String(url); this.readyState = 0; this.protocol = ''; this.extensions = ''; this.bufferedAmount = 0; this.binaryType = 'blob';
        this.onopen = this.onmessage = this.onerror = this.onclose = null;
        setTimeout(() => { this.readyState = 3; fire(this, 'error'); fire(this, 'close', false, false, CloseEvent, {code: 1006}); }, 100);
    }
    send() { throw new DOMException('WebSocket is not open', 'InvalidStateError'); }
    close() { this.readyState = 3; }
}
WebSocket.CONNECTING = 0; WebSocket.OPEN = 1; WebSocket.CLOSING = 2; WebSocket.CLOSED = 3;
def(g, 'WebSocket', WebSocket);
def(g, 'EventSource', class EventSource extends EventTarget { constructor(u) { super(); this.url = u; this.readyState = 2; } close() {} });

// ================================================================ what js.c calls

const key3 = extra => { const i = extra.indexOf(','), j = extra.indexOf(',', i + 1); return [+extra.slice(0, i), +extra.slice(i + 1, j), extra.slice(j + 1)]; };

return {
    // an event from the user: true if a script cancelled it
    dispatch(t, type, extra) {
        let ev;
        switch (type) {
        case 'click': case 'mousedown': case 'mouseup': case 'mousemove': case 'dblclick': {
            // where: the pointer's place in the page ("x,y" from the engine), or the element's middle
            const v = $.view();
            let x, y;
            if (extra) { const i = extra.indexOf(','); x = +extra.slice(0, i) - v[0]; y = +extra.slice(i + 1) - v[1]; }
            else { const r = $.rect(t); x = r ? r[0] - v[0] + r[2] / 2 : 0; y = r ? r[1] - v[1] + r[3] / 2 : 0; }
            const buttons = type === 'mousedown' || type === 'mousemove' ? 1 : 0;
            ev = new (type === 'click' ? PointerEvent : MouseEvent)(type, {bubbles: true, cancelable: true, clientX: x, clientY: y, pageX: x + v[0], pageY: y + v[1], buttons, detail: 1});
            if (type !== 'click' && type !== 'dblclick') {
                const p = new PointerEvent(type === 'mousedown' ? 'pointerdown' : type === 'mouseup' ? 'pointerup' : 'pointermove',
                                           {bubbles: true, cancelable: true, clientX: x, clientY: y, pageX: x + v[0], pageY: y + v[1], buttons, pointerId: 1, pointerType: 'mouse', isPrimary: true});
                p.isTrusted = true;
                dispatchOn(t, p);
                if (p.defaultPrevented) ev.preventDefault();
            }
            break;
        }
        case 'keydown': case 'keyup': {
            const [code, mods, key] = key3(extra || '0,0,');
            ev = new KeyboardEvent(type, {bubbles: true, cancelable: true, key, code: key.length === 1 ? (/[a-z]/i.test(key) ? 'Key' + key.toUpperCase() : /\d/.test(key) ? 'Digit' + key : '') : key,
                                          keyCode: KEY[key] || (key.length === 1 ? key.toUpperCase().charCodeAt(0) : code), ctrlKey: !!(mods & 1), shiftKey: !!(mods & 2), altKey: !!(mods & 4)});
            break;
        }
        case 'input': ev = new InputEvent(type, {bubbles: true, inputType: extra || 'insertText'}); break;
        case 'change': ev = new Event(type, {bubbles: true}); break;
        case 'submit': ev = new Event(type, {bubbles: true, cancelable: true}); break;
        case 'focus': case 'blur': ev = new FocusEvent(type, {}); break;
        case 'load': case 'error': ev = new Event(type, {}); break;
        default: ev = new Event(type, {bubbles: true});
        }
        ev.isTrusted = true;
        dispatchOn(t, ev);
        return ev.defaultPrevented;
    },
    timers: runTimers,
    fetchDone(id, status, type, headers, body) {
        const p = pending.get(id);
        if (!p) return;
        pending.delete(id);
        if (p.xhr) { p.xhr._done(status, type, headers, body); return; }
        if (status <= 0) { p.reject(new TypeError('Failed to fetch')); return; }
        p.resolve(new Response(body, {status, headers: headersFrom(headers, type), url: p.url}));
    },
    ready(phase) {
        if (phase === 1) {
            readyState = 'interactive';
            fire(document, 'readystatechange');
            fire(document, 'DOMContentLoaded', true);
        } else {
            readyState = 'complete';
            fire(document, 'readystatechange');
            const b = document.body;
            if (g.onload == null && b && $.attr(b, 'onload') !== null) g.onload = attrHandler(b, 'load');
            fire(win, 'load');
            fire(win, 'pageshow');
        }
    },
};
})()
