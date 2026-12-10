/*
 * GlyphexOS Browser - the Web API surface for page scripts, written on top
 * of the engine's natives (__gx, see js*.c). Evaluated once per page before
 * the page's own scripts. Values describe this device truthfully.
 */
(function () {
'use strict';
const G = globalThis;
const X = G.__gx;
const hide = (o, k, v) => Object.defineProperty(o, k, { value: v, writable: true, configurable: true, enumerable: false });
const getter = (o, k, get, set) => Object.defineProperty(o, k, { get, set, configurable: true, enumerable: true });
hide(G, '__gx', X);
for (const k of ['window', 'self', 'top', 'parent', 'frames', 'globalThis']) hide(G, k, G);
hide(G, 'console', Object.assign({ trace() {}, group() {}, groupCollapsed() {}, groupEnd() {}, table() {}, time() {},
  timeEnd() {}, timeLog() {}, count() {}, assert(c, ...a) { if (!c) X.console.error('Assertion failed', ...a); }, dir() {} }, X.console));
const report = e => { try { X.console.error(e && e.stack ? (e.message + ' ' + e.stack.split('\n')[0]) : String(e)); } catch (_) {} };

/* ------------------------------------------------------------ events */

const LISTENERS = Symbol('listeners'), HANDLERS = Symbol('handlers');

class Event {
  constructor(type, init) {
    init = init || {};
    hide(this, '_stop', false); hide(this, '_stopImm', false);
    this.type = String(type);
    this.bubbles = !!init.bubbles; this.cancelable = !!init.cancelable; this.composed = !!init.composed;
    this.defaultPrevented = false; this.isTrusted = false; this.target = null; this.currentTarget = null;
    this.eventPhase = 0; this.timeStamp = X.perfNow(); this.returnValue = true;
  }
  preventDefault() { if (this.cancelable) { this.defaultPrevented = true; this.returnValue = false; } }
  stopPropagation() { this._stop = true; }
  stopImmediatePropagation() { this._stop = this._stopImm = true; }
  composedPath() { return this._path ? this._path.slice() : []; }
  initEvent(type, bubbles, cancelable) { this.type = type; this.bubbles = !!bubbles; this.cancelable = !!cancelable; }
  get srcElement() { return this.target; }
  get cancelBubble() { return this._stop; }
  set cancelBubble(v) { if (v) this._stop = true; }
}
Event.NONE = 0; Event.CAPTURING_PHASE = 1; Event.AT_TARGET = 2; Event.BUBBLING_PHASE = 3;
class UIEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.view = i.view || G; this.detail = i.detail || 0; } }
class MouseEvent extends UIEvent {
  constructor(t, i) {
    super(t, i); i = i || {};
    for (const k of ['screenX', 'screenY', 'clientX', 'clientY', 'button', 'buttons', 'movementX', 'movementY'])
      this[k] = i[k] || 0;
    this.pageX = this.x = this.offsetX = this.clientX; this.pageY = this.y = this.offsetY = this.clientY;
    for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey']) this[k] = !!i[k];
    this.relatedTarget = i.relatedTarget || null;
  }
  getModifierState() { return false; }
}
class PointerEvent extends MouseEvent {
  constructor(t, i) { super(t, i); i = i || {}; this.pointerId = 1; this.pointerType = 'touch'; this.isPrimary = true;
    this.width = this.height = 20; this.pressure = 0.5; }
}
class KeyboardEvent extends UIEvent {
  constructor(t, i) { super(t, i); i = i || {}; this.key = i.key || ''; this.code = i.code || ''; this.keyCode = i.keyCode || 0;
    this.which = this.keyCode; this.repeat = !!i.repeat; for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey']) this[k] = !!i[k]; }
  getModifierState() { return false; }
}
class FocusEvent extends UIEvent {}
class InputEvent extends UIEvent { constructor(t, i) { super(t, i); i = i || {}; this.data = i.data ?? null; this.inputType = i.inputType || ''; } }
class CustomEvent extends Event { constructor(t, i) { super(t, i); this.detail = i && 'detail' in i ? i.detail : null; }
  initCustomEvent(t, b, c, d) { this.initEvent(t, b, c); this.detail = d; } }
class MessageEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.data = i.data ?? null; this.origin = i.origin || '';
  this.lastEventId = ''; this.source = i.source || null; this.ports = []; } }
class ProgressEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.lengthComputable = !!i.lengthComputable;
  this.loaded = i.loaded || 0; this.total = i.total || 0; } }
class CloseEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.code = i.code || 0; this.reason = i.reason || '';
  this.wasClean = !!i.wasClean; } }
class ErrorEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.message = i.message || ''; this.error = i.error ?? null;
  this.filename = i.filename || ''; this.lineno = 0; this.colno = 0; } }
class HashChangeEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.oldURL = i.oldURL || ''; this.newURL = i.newURL || ''; } }
class PopStateEvent extends Event { constructor(t, i) { super(t, i); this.state = i && i.state; } }
class SubmitEvent extends Event { constructor(t, i) { super(t, i); this.submitter = i && i.submitter || null; } }
class StorageEvent extends Event {}
class PageTransitionEvent extends Event { constructor(t, i) { super(t, i); this.persisted = false; } }
class AnimationEvent extends Event {}
class TransitionEvent extends Event {}
class TouchEvent extends UIEvent { constructor(t, i) { super(t, i); this.touches = []; this.targetTouches = []; this.changedTouches = []; } }
class WheelEvent extends MouseEvent {}
class PromiseRejectionEvent extends Event { constructor(t, i) { super(t, i); this.promise = i && i.promise; this.reason = i && i.reason; } }
class SecurityPolicyViolationEvent extends Event {}

function EventTarget() {}
EventTarget.prototype.addEventListener = function (type, fn, opts) {
  if (!fn) return;
  const capture = typeof opts === 'boolean' ? opts : !!(opts && opts.capture);
  const once = !!(opts && typeof opts === 'object' && opts.once);
  const signal = opts && typeof opts === 'object' && opts.signal;
  if (!this[LISTENERS]) hide(this, LISTENERS, {});
  const l = this[LISTENERS][type] || (this[LISTENERS][type] = []);
  if (l.some(e => e.fn === fn && e.capture === capture)) return;
  const entry = { fn, capture, once };
  l.push(entry);
  if (signal) signal.addEventListener('abort', () => this.removeEventListener(type, fn, opts));
};
EventTarget.prototype.removeEventListener = function (type, fn, opts) {
  const capture = typeof opts === 'boolean' ? opts : !!(opts && opts.capture);
  const l = this[LISTENERS] && this[LISTENERS][type];
  if (!l) return;
  const i = l.findIndex(e => e.fn === fn && e.capture === capture);
  if (i >= 0) l.splice(i, 1);
};
EventTarget.prototype.dispatchEvent = function (ev) { return dispatch(this, ev); };
G.EventTarget = EventTarget;

function parentOf(t) {
  if (t === G) return null;
  if (t && t.nodeType === 9) return G;
  if (t && t.nodeType) return t.parentNode || (t.__host || null);
  return null;
}

function invoke(t, ev, capturePhase) {
  ev.currentTarget = t;
  const l = t[LISTENERS] && t[LISTENERS][ev.type];
  if (l && l.length) {
    for (const e of l.slice()) {
      if (ev._stopImm) break;
      if (capturePhase !== null && e.capture !== capturePhase) continue;
      if (e.once) t.removeEventListener(ev.type, e.fn, e.capture);
      try {
        if (typeof e.fn === 'function') e.fn.call(t, ev); else if (e.fn && typeof e.fn.handleEvent === 'function') e.fn.handleEvent(ev);
      } catch (err) { report(err); }
    }
  }
  if (capturePhase === true) return;
  const h = handlerOf(t, ev.type);
  if (h && !ev._stopImm) {
    try { const r = h.call(t, ev); if (r === false) ev.preventDefault(); } catch (err) { report(err); }
  }
}

function dispatch(target, ev) {
  if (!(ev instanceof Event)) throw new TypeError('dispatchEvent: not an Event');
  ev.target = target;
  const path = [];
  for (let t = target; t; t = parentOf(t)) path.push(t);
  hide(ev, '_path', path);
  for (let i = path.length - 1; i > 0 && !ev._stop; i--) { ev.eventPhase = 1; invoke(path[i], ev, true); }
  if (!ev._stop) { ev.eventPhase = 2; invoke(target, ev, null); }
  if (ev.bubbles) for (let i = 1; i < path.length && !ev._stop; i++) { ev.eventPhase = 3; invoke(path[i], ev, false); }
  ev.eventPhase = 0; ev.currentTarget = null;
  return !ev.defaultPrevented;
}

const EVENT_CLASS = { click: MouseEvent, dblclick: MouseEvent, mousedown: MouseEvent, mouseup: MouseEvent,
  mousemove: MouseEvent, mouseover: MouseEvent, mouseout: MouseEvent, contextmenu: MouseEvent,
  pointerdown: PointerEvent, pointerup: PointerEvent, pointermove: PointerEvent, keydown: KeyboardEvent,
  keyup: KeyboardEvent, input: InputEvent, focus: FocusEvent, blur: FocusEvent, submit: SubmitEvent };
const BUBBLES = new Set(['click', 'mousedown', 'mouseup', 'pointerdown', 'pointerup', 'input', 'change', 'submit',
  'keydown', 'keyup', 'DOMContentLoaded', 'readystatechange']);
hide(G, '__dispatch', function (target, type, init) {
  if (target === undefined || target === null) return true;
  const C = EVENT_CLASS[type] || Event;
  init = Object.assign({ bubbles: BUBBLES.has(type), cancelable: type !== 'load' && type !== 'error' }, init || {});
  if (type === 'readystatechange') init.bubbles = false;
  const ev = new C(type, init);
  ev.isTrusted = true;
  return dispatch(target, ev);
});

/* on<event> handler properties and attributes */
const HANDLER_NAMES = ['abort', 'blur', 'change', 'click', 'close', 'contextmenu', 'dblclick', 'error', 'focus', 'input',
  'keydown', 'keypress', 'keyup', 'load', 'mousedown', 'mousemove', 'mouseout', 'mouseover', 'mouseup', 'pointerdown',
  'pointerup', 'pointermove', 'reset', 'resize', 'scroll', 'select', 'submit', 'toggle', 'touchstart', 'touchend',
  'touchmove', 'wheel', 'animationend', 'transitionend', 'beforeunload', 'unload', 'hashchange', 'popstate', 'message',
  'storage', 'online', 'offline', 'pageshow', 'pagehide', 'readystatechange', 'visibilitychange', 'loadend', 'progress',
  'timeout', 'open', 'loadstart', 'unhandledrejection', 'securitypolicyviolation'];
function handlerOf(t, type) {
  const own = t[HANDLERS] && t[HANDLERS][type];
  if (own !== undefined) return own;
  if (t && t.nodeType === 1 && typeof t.getAttribute === 'function') {
    const code = t.getAttribute('on' + type);
    if (code) {
      let f = null;
      try { f = new Function('event', code); } catch (e) { report(e); }
      if (!t[HANDLERS]) hide(t, HANDLERS, {});
      t[HANDLERS][type] = f;
      return f;
    }
  }
  if (t === G && type in G.__bodyHandlers) return G.__bodyHandlers[type];
  return null;
}
hide(G, '__bodyHandlers', {});
function defineHandlers(proto) {
  for (const n of HANDLER_NAMES) {
    Object.defineProperty(proto, 'on' + n, {
      get() { return (this[HANDLERS] && this[HANDLERS][n]) || null; },
      set(v) { if (!this[HANDLERS]) hide(this, HANDLERS, {}); this[HANDLERS][n] = typeof v === 'function' ? v : null; },
      configurable: true, enumerable: true });
  }
}
for (const k of Object.getOwnPropertyNames(EventTarget.prototype)) hide(G, k, EventTarget.prototype[k]);
defineHandlers(G);

/* ------------------------------------------------------------ DOM classes */

const NP = X.NodeProto;
function illegal() { throw new TypeError('Illegal constructor'); }
function Node() { illegal(); }
Node.prototype = NP;
hide(NP, 'constructor', Node);
Object.setPrototypeOf(NP, EventTarget.prototype);
Object.assign(Node, { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4, COMMENT_NODE: 8,
  DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11, DOCUMENT_POSITION_DISCONNECTED: 1,
  DOCUMENT_POSITION_PRECEDING: 2, DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8,
  DOCUMENT_POSITION_CONTAINED_BY: 16 });
Object.assign(NP, Node);
const protos = {};
hide(G, '__protos', protos);
function mk(name, parent, tags) {
  const C = function () { illegal(); };
  Object.defineProperty(C, 'name', { value: name });
  C.prototype = Object.create(parent.prototype, { constructor: { value: C, writable: true, configurable: true } });
  Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
  Object.setPrototypeOf(C, parent);
  hide(G, name, C);
  if (tags) for (const t of tags) protos[t] = C.prototype;
  return C;
}
const CharacterData = mk('CharacterData', Node);
const Text = mk('Text', CharacterData, ['#text']);
const Comment = mk('Comment', CharacterData, ['#comment']);
const Document = mk('Document', Node);
const HTMLDocument = mk('HTMLDocument', Document, ['#document']);
const DocumentFragment = mk('DocumentFragment', Node, ['#fragment']);
const ShadowRoot = mk('ShadowRoot', DocumentFragment);
const Element = mk('Element', Node);
const HTMLElement = mk('HTMLElement', Element, ['*']);
const SVGElement = mk('SVGElement', Element);
mk('SVGSVGElement', SVGElement, ['svg']);
mk('SVGGraphicsElement', SVGElement, ['path', 'g', 'circle', 'rect', 'line', 'polygon', 'polyline', 'use', 'symbol', 'ellipse', 'text']);
const TAGS = { HTMLAnchorElement: ['a'], HTMLAreaElement: ['area'], HTMLAudioElement: null, HTMLBRElement: ['br'],
  HTMLBaseElement: ['base'], HTMLBodyElement: ['body'], HTMLButtonElement: ['button'], HTMLCanvasElement: ['canvas'],
  HTMLDListElement: ['dl'], HTMLDataElement: ['data'], HTMLDataListElement: ['datalist'], HTMLDetailsElement: ['details'],
  HTMLDialogElement: ['dialog'], HTMLDivElement: ['div'], HTMLEmbedElement: ['embed'], HTMLFieldSetElement: ['fieldset'],
  HTMLFormElement: ['form'], HTMLHRElement: ['hr'], HTMLHeadElement: ['head'],
  HTMLHeadingElement: ['h1', 'h2', 'h3', 'h4', 'h5', 'h6'], HTMLHtmlElement: ['html'], HTMLIFrameElement: ['iframe'],
  HTMLImageElement: ['img'], HTMLInputElement: ['input'], HTMLLIElement: ['li'], HTMLLabelElement: ['label'],
  HTMLLegendElement: ['legend'], HTMLLinkElement: ['link'], HTMLMapElement: ['map'], HTMLMetaElement: ['meta'],
  HTMLMeterElement: ['meter'], HTMLOListElement: ['ol'], HTMLObjectElement: ['object'], HTMLOptGroupElement: ['optgroup'],
  HTMLOptionElement: ['option'], HTMLOutputElement: ['output'], HTMLParagraphElement: ['p'], HTMLPictureElement: ['picture'],
  HTMLPreElement: ['pre', 'listing', 'xmp'], HTMLProgressElement: ['progress'], HTMLQuoteElement: ['blockquote', 'q'],
  HTMLScriptElement: ['script'], HTMLSelectElement: ['select'], HTMLSlotElement: ['slot'], HTMLSourceElement: ['source'],
  HTMLSpanElement: ['span'], HTMLStyleElement: ['style'], HTMLTableCaptionElement: ['caption'],
  HTMLTableCellElement: ['td', 'th'], HTMLTableColElement: ['col', 'colgroup'], HTMLTableElement: ['table'],
  HTMLTableRowElement: ['tr'], HTMLTableSectionElement: ['thead', 'tbody', 'tfoot'], HTMLTemplateElement: ['template'],
  HTMLTextAreaElement: ['textarea'], HTMLTimeElement: ['time'], HTMLTitleElement: ['title'], HTMLTrackElement: ['track'],
  HTMLUListElement: ['ul'], HTMLUnknownElement: null };
const HTMLMediaElement = mk('HTMLMediaElement', HTMLElement);
mk('HTMLVideoElement', HTMLMediaElement, ['video']);
for (const [name, tags] of Object.entries(TAGS))
  if (!G[name]) mk(name, name === 'HTMLAudioElement' ? HTMLMediaElement : HTMLElement, tags);
G.HTMLAudioElement && (protos.audio = G.HTMLAudioElement.prototype);

const document = X.document;
Object.setPrototypeOf(document, HTMLDocument.prototype);
hide(G, 'document', document);

/* lists */
function NodeList() { illegal(); }
NodeList.prototype = Object.create(Array.prototype, { constructor: { value: NodeList } });
NodeList.prototype.item = function (i) { return this[i] ?? null; };
Object.defineProperty(NodeList.prototype, Symbol.toStringTag, { value: 'NodeList' });
function HTMLCollection() { illegal(); }
HTMLCollection.prototype = Object.create(NodeList.prototype, { constructor: { value: HTMLCollection } });
HTMLCollection.prototype.namedItem = function (n) { return this.find(e => e.id === n || e.getAttribute('name') === n) || null; };
Object.defineProperty(HTMLCollection.prototype, Symbol.toStringTag, { value: 'HTMLCollection' });
hide(G, 'NodeList', NodeList); hide(G, 'HTMLCollection', HTMLCollection);
const nl = a => Object.setPrototypeOf(a, NodeList.prototype);
const hc = a => Object.setPrototypeOf(a, HTMLCollection.prototype);

/* Node */
Object.defineProperties(NP, {
  childNodes: { get() { return nl(this.__childNodes); }, configurable: true },
  baseURI: { get() { return location.href; }, configurable: true },
});
Object.assign(NP, {
  getRootNode() { let n = this; while (n.parentNode) n = n.parentNode; return n; },
  isSameNode(o) { return this === o; },
  isEqualNode(o) { return !!o && this.nodeType === o.nodeType && (this.outerHTML ?? this.textContent) === (o.outerHTML ?? o.textContent); },
  normalize() {},
  compareDocumentPosition(o) {
    if (o === this) return 0;
    if (this.contains(o)) return 20;
    if (o.contains && o.contains(this)) return 10;
    const all = [...document.__querySelectorAll('*')];
    const a = all.indexOf(this.nodeType === 1 ? this : this.parentNode), b = all.indexOf(o.nodeType === 1 ? o : o.parentNode);
    if (a < 0 || b < 0) return 1 | 32;
    return b > a ? 4 : 2;
  },
  lookupNamespaceURI() { return null; },
  isDefaultNamespace() { return true; },
});
/* ParentNode / ChildNode mixins */
const toNode = v => (v && v.nodeType) ? v : document.createTextNode(String(v));
const mixin = {
  append(...a) { for (const v of a) this.appendChild(toNode(v)); },
  prepend(...a) { const f = this.firstChild; for (const v of a) this.insertBefore(toNode(v), f); },
  replaceChildren(...a) { while (this.firstChild) this.removeChild(this.firstChild); this.append(...a); },
  before(...a) { const p = this.parentNode; if (p) for (const v of a) p.insertBefore(toNode(v), this); },
  after(...a) { const p = this.parentNode; if (!p) return; let r = this.nextSibling; for (const v of a) p.insertBefore(toNode(v), r); },
  replaceWith(...a) { const p = this.parentNode; if (!p) return; const r = this.nextSibling; p.removeChild(this); for (const v of a) p.insertBefore(toNode(v), r); },
  querySelector(s) { return this.__querySelector(s); },
  querySelectorAll(s) { return nl(this.__querySelectorAll(s)); },
  getElementsByTagName(t) { return hc(this.__getElementsByTagName(t)); },
  getElementsByTagNameNS(ns, t) { return hc(this.__getElementsByTagName(t)); },
  getElementsByClassName(c) { return hc(this.__getElementsByClassName(c)); },
};
Object.assign(NP, mixin);
getter(NP, 'children', function () { return hc(this.__children); });

/* CharacterData */
Object.assign(CharacterData.prototype, {
  appendData(s) { this.data += s; }, deleteData(o, c) { const d = this.data; this.data = d.slice(0, o) + d.slice(o + c); },
  insertData(o, s) { const d = this.data; this.data = d.slice(0, o) + s + d.slice(o); },
  replaceData(o, c, s) { const d = this.data; this.data = d.slice(0, o) + s + d.slice(o + c); },
  substringData(o, c) { return this.data.substr(o, c); },
  splitText(o) { const d = this.data; this.data = d.slice(0, o); const t = document.createTextNode(d.slice(o)); this.after(t); return t; },
});
getter(CharacterData.prototype, 'length', function () { return this.data.length; });
getter(Text.prototype, 'wholeText', function () { return this.data; });

/* ---- Element */
const EP = Element.prototype;
const camel2kebab = s => s.replace(/[A-Z]/g, m => '-' + m.toLowerCase()).replace(/^(webkit|moz|ms)-/, '-$1-');
const kebab2camel = s => s.replace(/-([a-z])/g, (_, c) => c.toUpperCase());

class DOMTokenList {
  constructor(el, attr) { hide(this, '_el', el); hide(this, '_attr', attr); }
  get _list() { return (this._el.getAttribute(this._attr) || '').split(/\s+/).filter(Boolean); }
  _set(l) { this._el.setAttribute(this._attr, l.join(' ')); }
  get length() { return this._list.length; }
  get value() { return this._el.getAttribute(this._attr) || ''; }
  set value(v) { this._el.setAttribute(this._attr, v); }
  item(i) { return this._list[i] ?? null; }
  contains(t) { return this._list.includes(String(t)); }
  add(...t) { const l = this._list; for (const x of t) if (!l.includes(String(x))) l.push(String(x)); this._set(l); }
  remove(...t) { this._set(this._list.filter(x => !t.map(String).includes(x))); }
  toggle(t, force) {
    t = String(t);
    const has = this.contains(t);
    if (force === true || (force === undefined && !has)) { if (!has) this.add(t); return true; }
    if (has) this.remove(t);
    return false;
  }
  replace(a, b) { const l = this._list; const i = l.indexOf(a); if (i < 0) return false; l[i] = b; this._set(l); return true; }
  supports() { return true; }
  forEach(f, t) { this._list.forEach(f, t); }
  entries() { return this._list.entries(); }
  keys() { return this._list.keys(); }
  values() { return this._list.values(); }
  [Symbol.iterator]() { return this._list[Symbol.iterator](); }
  toString() { return this.value; }
}
hide(G, 'DOMTokenList', DOMTokenList);

function parseDecls(text) {
  const m = new Map();
  for (const part of (text || '').split(';')) {
    const i = part.indexOf(':');
    if (i < 0) continue;
    const k = part.slice(0, i).trim().toLowerCase(), v = part.slice(i + 1).trim();
    if (k) m.set(k, v);
  }
  return m;
}
function CSSStyleDeclaration() { illegal(); }
const STYLE_EL = Symbol('el');
CSSStyleDeclaration.prototype = {
  getPropertyValue(k) { const v = parseDecls(this[STYLE_EL].getAttribute('style')).get(String(k).toLowerCase()); return v ? v.replace(/\s*!important$/, '') : ''; },
  getPropertyPriority(k) { const v = parseDecls(this[STYLE_EL].getAttribute('style')).get(k) || ''; return /!important$/.test(v) ? 'important' : ''; },
  setProperty(k, v, prio) {
    const el = this[STYLE_EL];
    const m = parseDecls(el.getAttribute('style'));
    k = String(k).toLowerCase();
    if (v === null || v === undefined || v === '') m.delete(k); else m.set(k, String(v) + (prio === 'important' ? ' !important' : ''));
    el.setAttribute('style', [...m].map(([a, b]) => a + ': ' + b).join('; '));
  },
  removeProperty(k) { const v = this.getPropertyValue(k); this.setProperty(k, ''); return v; },
  item(i) { return [...parseDecls(this[STYLE_EL].getAttribute('style')).keys()][i] || ''; },
  get length() { return parseDecls(this[STYLE_EL].getAttribute('style')).size; },
  get cssText() { return this[STYLE_EL].getAttribute('style') || ''; },
  set cssText(v) { this[STYLE_EL].setAttribute('style', String(v)); },
  get cssFloat() { return this.getPropertyValue('float'); },
  set cssFloat(v) { this.setProperty('float', v); },
  constructor: CSSStyleDeclaration,
};
hide(G, 'CSSStyleDeclaration', CSSStyleDeclaration);
const STYLE = Symbol('style');
function styleOf(el) {
  if (el[STYLE]) return el[STYLE];
  const base = Object.create(CSSStyleDeclaration.prototype);
  hide(base, STYLE_EL, el);
  const p = new Proxy(base, {
    get(t, k) {
      if (typeof k === 'symbol' || k in t) return Reflect.get(t, k, p);
      if (/^\d+$/.test(k)) return t.item(+k);
      return t.getPropertyValue(camel2kebab(k));
    },
    set(t, k, v) {
      if (typeof k === 'symbol' || k in CSSStyleDeclaration.prototype) return Reflect.set(t, k, v, p);
      t.setProperty(k.startsWith('--') ? k : camel2kebab(k), v);
      return true;
    },
    has(t, k) { return typeof k === 'string' || k in t; },
  });
  hide(el, STYLE, p);
  return p;
}

const DATASET = Symbol('dataset');
function datasetOf(el) {
  if (el[DATASET]) return el[DATASET];
  const p = new Proxy({}, {
    get(t, k) { if (typeof k !== 'string') return undefined; const v = el.getAttribute('data-' + camel2kebab(k)); return v === null ? undefined : v; },
    set(t, k, v) { el.setAttribute('data-' + camel2kebab(k), String(v)); return true; },
    deleteProperty(t, k) { el.removeAttribute('data-' + camel2kebab(k)); return true; },
    has(t, k) { return el.hasAttribute('data-' + camel2kebab(k)); },
    ownKeys() { return el.getAttributeNames().filter(n => n.startsWith('data-')).map(n => kebab2camel(n.slice(5))); },
    getOwnPropertyDescriptor(t, k) {
      const v = el.getAttribute('data-' + camel2kebab(k));
      return v === null ? undefined : { value: v, enumerable: true, configurable: true, writable: true };
    },
  });
  hide(el, DATASET, p);
  return p;
}

class DOMRect {
  constructor(x = 0, y = 0, w = 0, h = 0) { this.x = x; this.y = y; this.width = w; this.height = h; }
  get top() { return Math.min(this.y, this.y + this.height); }
  get left() { return Math.min(this.x, this.x + this.width); }
  get right() { return Math.max(this.x, this.x + this.width); }
  get bottom() { return Math.max(this.y, this.y + this.height); }
  toJSON() { return { x: this.x, y: this.y, width: this.width, height: this.height, top: this.top, left: this.left, right: this.right, bottom: this.bottom }; }
  static fromRect(r) { r = r || {}; return new DOMRect(r.x, r.y, r.width, r.height); }
}
hide(G, 'DOMRect', DOMRect);
hide(G, 'DOMRectReadOnly', DOMRect);
const rectOf = el => { const r = el.__rect && el.__rect(); return r ? new DOMRect(r[0], r[1], r[2], r[3]) : new DOMRect(); };

const reflect = (proto, list, kind) => {
  for (const name of list) {
    const attr = name.toLowerCase();
    if (kind === 'bool') getter(proto, name, function () { return this.hasAttribute(attr); },
      function (v) { if (v) this.setAttribute(attr, ''); else this.removeAttribute(attr); });
    else if (kind === 'url') getter(proto, name, function () { return this.__resolved(attr); }, function (v) { this.setAttribute(attr, String(v)); });
    else if (kind === 'int') getter(proto, name, function () { const v = parseInt(this.getAttribute(attr), 10); return isNaN(v) ? 0 : v; },
      function (v) { this.setAttribute(attr, String(v | 0)); });
    else getter(proto, name, function () { return this.getAttribute(attr) ?? ''; }, function (v) { this.setAttribute(attr, String(v)); });
  }
};

Object.defineProperties(EP, {
  classList: { get() { return this._cl || (hide(this, '_cl', new DOMTokenList(this, 'class')), this._cl); }, set(v) { this.className = v; }, configurable: true },
  attributes: { get() {
    const a = this.getAttributeNames().map(n => ({ name: n, localName: n, value: this.getAttribute(n), nodeName: n, specified: true, namespaceURI: null }));
    a.getNamedItem = n => a.find(x => x.name === n) || null;
    a.item = i => a[i] || null;
    return a;
  }, configurable: true },
  namespaceURI: { get() { return this.tagName === 'SVG' || this instanceof SVGElement ? 'http://www.w3.org/2000/svg' : 'http://www.w3.org/1999/xhtml'; }, configurable: true },
  prefix: { get() { return null; }, configurable: true },
  scrollTop: { get() { return 0; }, set() {}, configurable: true },
  scrollLeft: { get() { return 0; }, set() {}, configurable: true },
  scrollWidth: { get() { return rectOf(this).width; }, configurable: true },
  scrollHeight: { get() { return rectOf(this).height; }, configurable: true },
  clientWidth: { get() { return rectOf(this).width; }, configurable: true },
  clientHeight: { get() { return rectOf(this).height; }, configurable: true },
  clientTop: { get() { return 0; }, configurable: true },
  clientLeft: { get() { return 0; }, configurable: true },
  shadowRoot: { get() { return this._shadow || null; }, configurable: true },
  slot: { get() { return this.getAttribute('slot') || ''; }, configurable: true },
});
Object.assign(EP, {
  getBoundingClientRect() { return rectOf(this); },
  getClientRects() { const r = rectOf(this); return r.width || r.height ? [r] : []; },
  getAttributeNS(ns, n) { return this.getAttribute(n); },
  setAttributeNS(ns, n, v) { this.setAttribute(n.replace(/^.*:/, ''), v); },
  removeAttributeNS(ns, n) { this.removeAttribute(n); },
  hasAttributeNS(ns, n) { return this.hasAttribute(n); },
  hasAttributes() { return this.getAttributeNames().length > 0; },
  getAttributeNode(n) { const v = this.getAttribute(n); return v === null ? null : { name: n, value: v }; },
  toggleAttribute(n, force) {
    const has = this.hasAttribute(n);
    if (force === true || (force === undefined && !has)) { this.setAttribute(n, ''); return true; }
    this.removeAttribute(n); return false;
  },
  insertAdjacentElement(pos, el) {
    pos = pos.toLowerCase();
    if (pos === 'beforebegin') this.before(el); else if (pos === 'afterbegin') this.prepend(el);
    else if (pos === 'beforeend') this.append(el); else if (pos === 'afterend') this.after(el);
    return el;
  },
  insertAdjacentText(pos, t) { this.insertAdjacentElement(pos, document.createTextNode(t)); },
  scrollIntoView() {}, scroll() {}, scrollTo() {}, scrollBy() {},
  focus() { document.__active = this; G.__dispatch(this, 'focus', { bubbles: false }); },
  blur() { if (document.__active === this) document.__active = null; G.__dispatch(this, 'blur', { bubbles: false }); },
  attachShadow(init) {
    const host = document.createElement('div');
    host.setAttribute('data-shadow-root', init && init.mode || 'open');
    this.insertBefore(host, this.firstChild);
    hide(this, '_shadow', host);
    hide(host, 'host', this);
    hide(host, 'mode', init && init.mode || 'open');
    return host;
  },
  animate() { return { finished: Promise.resolve(), cancel() {}, play() {}, pause() {}, finish() {}, onfinish: null, addEventListener() {} }; },
  getAnimations() { return []; },
  requestFullscreen() { return Promise.reject(new TypeError('not supported')); },
  setPointerCapture() {}, releasePointerCapture() {}, hasPointerCapture() { return false; },
  checkVisibility() { return rectOf(this).height > 0; },
});

/* ---- HTMLElement */
const HP = HTMLElement.prototype;
Object.defineProperties(HP, {
  style: { get() { return styleOf(this); }, set(v) { this.setAttribute('style', String(v)); }, configurable: true },
  dataset: { get() { return datasetOf(this); }, configurable: true },
  innerText: { get() { return this.textContent; }, set(v) { this.textContent = v; }, configurable: true },
  outerText: { get() { return this.textContent; }, configurable: true },
  offsetWidth: { get() { return Math.round(rectOf(this).width); }, configurable: true },
  offsetHeight: { get() { return Math.round(rectOf(this).height); }, configurable: true },
  offsetTop: { get() { return Math.round(rectOf(this).y); }, configurable: true },
  offsetLeft: { get() { return Math.round(rectOf(this).x); }, configurable: true },
  offsetParent: { get() { return rectOf(this).height || rectOf(this).width ? document.body : null; }, configurable: true },
  isContentEditable: { get() { return this.getAttribute('contenteditable') === 'true'; }, configurable: true },
  tabIndex: { get() { const v = this.getAttribute('tabindex'); return v === null ? -1 : (parseInt(v, 10) || 0); }, set(v) { this.setAttribute('tabindex', String(v)); }, configurable: true },
});
reflect(HP, ['title', 'lang', 'dir', 'accessKey', 'contentEditable', 'role', 'enterKeyHint', 'inputMode', 'nonce']);
reflect(HP, ['hidden', 'draggable', 'inert', 'translate', 'spellcheck', 'autofocus'], 'bool');
HP.click = function () {
  const ok = G.__dispatch(this, 'click', { bubbles: true, cancelable: true });
  if (!ok) return;
  if (this.tagName === 'A' && this.hasAttribute('href')) location.href = this.href;
  else if ((this.tagName === 'BUTTON' && (this.type || 'submit') === 'submit') || (this.tagName === 'INPUT' && /^(submit|image)$/.test(this.type))) {
    const f = this.form;
    if (f) f.requestSubmit(this);
  } else if (this.tagName === 'INPUT' && /^(checkbox|radio)$/.test(this.type)) {
    this.checked = this.type === 'radio' ? true : !this.checked;
    G.__dispatch(this, 'input', { bubbles: true }); G.__dispatch(this, 'change', { bubbles: true });
  }
};
defineHandlers(HP);
defineHandlers(Document.prototype);
defineHandlers(SVGElement.prototype);

/* anchors (and areas): URL parts */
const URL_PARTS = ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin', 'username', 'password'];
function urlParts(proto, attr) {
  getter(proto, 'href', function () { return this.__resolved(attr) || this.getAttribute(attr) || ''; },
    function (v) { this.setAttribute(attr, String(v)); });
  for (const p of URL_PARTS) getter(proto, p, function () { try { return new URL(this.href)[p]; } catch (e) { return ''; } },
    function (v) { try { const u = new URL(this.href); u[p] = v; this.setAttribute(attr, u.href); } catch (e) {} });
  proto.toString = function () { return this.href; };
}
urlParts(G.HTMLAnchorElement.prototype, 'href');
urlParts(G.HTMLAreaElement.prototype, 'href');
reflect(G.HTMLAnchorElement.prototype, ['target', 'download', 'rel', 'hreflang', 'type', 'referrerPolicy', 'ping']);
getter(G.HTMLAnchorElement.prototype, 'text', function () { return this.textContent; }, function (v) { this.textContent = v; });
getter(G.HTMLAnchorElement.prototype, 'relList', function () { return new DOMTokenList(this, 'rel'); });

/* images */
const IMG = G.HTMLImageElement.prototype;
getter(IMG, 'src', function () { return this.__resolved('src'); }, function (v) { this.setAttribute('src', String(v)); });
getter(IMG, 'currentSrc', function () { return this.src; });
reflect(IMG, ['alt', 'srcset', 'sizes', 'crossOrigin', 'useMap', 'loading', 'decoding', 'referrerPolicy', 'fetchPriority']);
reflect(IMG, ['isMap'], 'bool');
getter(IMG, 'naturalWidth', function () { const n = this.__natural(); return n ? n[0] : 0; });
getter(IMG, 'naturalHeight', function () { const n = this.__natural(); return n ? n[1] : 0; });
getter(IMG, 'complete', function () { const n = this.__natural(); return !this.getAttribute('src') || (n ? n[2] : false); });
getter(IMG, 'width', function () { const v = this.getAttribute('width'); return v !== null ? (parseInt(v, 10) || 0) : (Math.round(rectOf(this).width) || this.naturalWidth); },
  function (v) { this.setAttribute('width', String(v | 0)); });
getter(IMG, 'height', function () { const v = this.getAttribute('height'); return v !== null ? (parseInt(v, 10) || 0) : (Math.round(rectOf(this).height) || this.naturalHeight); },
  function (v) { this.setAttribute('height', String(v | 0)); });
IMG.decode = function () { return Promise.resolve(); };
function Image(w, h) { const i = document.createElement('img'); if (w !== undefined) i.width = w; if (h !== undefined) i.height = h; return i; }
Image.prototype = IMG;
hide(G, 'Image', Image);

/* forms */
const INPUT = G.HTMLInputElement.prototype, TA = G.HTMLTextAreaElement.prototype, SEL = G.HTMLSelectElement.prototype;
const BTN = G.HTMLButtonElement.prototype, FORM = G.HTMLFormElement.prototype, OPT = G.HTMLOptionElement.prototype;
for (const P of [INPUT, TA, SEL, BTN, G.HTMLFieldSetElement.prototype, G.HTMLOutputElement.prototype, G.HTMLObjectElement.prototype]) {
  reflect(P, ['name']);
  reflect(P, ['disabled', 'required', 'autofocus'], 'bool');
  getter(P, 'form', function () { const id = this.getAttribute('form'); return id ? document.getElementById(id) : this.closest('form'); });
  getter(P, 'labels', function () { return nl(this.id ? [...document.querySelectorAll('label[for="' + this.id + '"]')] : []); });
  getter(P, 'validity', function () { return { valid: true, valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false,
    tooShort: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: false }; });
  getter(P, 'validationMessage', function () { return ''; });
  getter(P, 'willValidate', function () { return true; });
  P.checkValidity = P.reportValidity = function () { return true; };
  P.setCustomValidity = function () {};
}
for (const P of [INPUT, TA]) {
  getter(P, 'value', function () { return this.__value(); }, function (v) { this.__value(v === null || v === undefined ? '' : String(v)); });
  getter(P, 'defaultValue', function () { return P === TA ? this.textContent : (this.getAttribute('value') || ''); },
    function (v) { if (P === TA) this.textContent = v; else this.setAttribute('value', v); });
  reflect(P, ['placeholder', 'autocomplete', 'wrap', 'dirName', 'inputMode']);
  reflect(P, ['readOnly'], 'bool');
  reflect(P, ['maxLength', 'minLength', 'rows', 'cols', 'size'], 'int');
  P.select = P.setSelectionRange = P.setRangeText = function () {};
  getter(P, 'selectionStart', function () { return this.value.length; }, function () {});
  getter(P, 'selectionEnd', function () { return this.value.length; }, function () {});
}
getter(INPUT, 'type', function () { return (this.getAttribute('type') || 'text').toLowerCase(); }, function (v) { this.setAttribute('type', v); });
getter(TA, 'type', function () { return 'textarea'; });
getter(INPUT, 'checked', function () { return this.__checked(); }, function (v) { this.__checked(!!v); });
getter(INPUT, 'defaultChecked', function () { return this.hasAttribute('checked'); }, function (v) { this.toggleAttribute('checked', !!v); });
reflect(INPUT, ['accept', 'alt', 'max', 'min', 'pattern', 'step', 'formAction', 'formMethod', 'formEnctype', 'formTarget', 'list']);
reflect(INPUT, ['multiple', 'formNoValidate', 'indeterminate'], 'bool');
getter(INPUT, 'valueAsNumber', function () { const n = parseFloat(this.value); return isNaN(n) ? NaN : n; }, function (v) { this.value = String(v); });
getter(INPUT, 'files', function () { return []; });
getter(BTN, 'type', function () { return (this.getAttribute('type') || 'submit').toLowerCase(); }, function (v) { this.setAttribute('type', v); });
getter(BTN, 'value', function () { return this.getAttribute('value') || ''; }, function (v) { this.setAttribute('value', v); });
reflect(BTN, ['formAction', 'formMethod']);
getter(SEL, 'value', function () { return this.__value(); }, function (v) { this.__value(String(v)); });
getter(SEL, 'selectedIndex', function () { return this.__selectedIndex(); }, function (v) { this.__selectedIndex(v | 0); });
getter(SEL, 'options', function () {
  const o = hc([...this.querySelectorAll('option')]);
  const sel = this;
  o.add = (opt, before) => sel.insertBefore(opt, typeof before === 'number' ? o[before] || null : before || null);
  o.remove = i => { const x = o[i]; if (x) x.remove(); };
  Object.defineProperty(o, 'selectedIndex', { get: () => sel.selectedIndex, set: v => { sel.selectedIndex = v; } });
  return o;
});
getter(SEL, 'selectedOptions', function () { const o = this.options; return hc(o[this.selectedIndex] ? [o[this.selectedIndex]] : []); });
getter(SEL, 'length', function () { return this.options.length; });
getter(SEL, 'type', function () { return this.hasAttribute('multiple') ? 'select-multiple' : 'select-one'; });
reflect(SEL, ['multiple'], 'bool');
SEL.add = function (o, b) { this.options.add(o, b); };
SEL.item = function (i) { return this.options[i] || null; };
getter(OPT, 'value', function () { return this.__value(); }, function (v) { this.setAttribute('value', v); });
getter(OPT, 'text', function () { return this.textContent.trim(); }, function (v) { this.textContent = v; });
getter(OPT, 'label', function () { return this.getAttribute('label') || this.text; });
getter(OPT, 'index', function () { const s = this.closest('select'); return s ? [...s.options].indexOf(this) : 0; });
getter(OPT, 'selected', function () { const s = this.closest('select'); return s ? s.selectedIndex === this.index : this.hasAttribute('selected'); },
  function (v) { const s = this.closest('select'); if (s && v) s.selectedIndex = this.index; });
getter(OPT, 'defaultSelected', function () { return this.hasAttribute('selected'); }, function (v) { this.toggleAttribute('selected', !!v); });
reflect(OPT, ['disabled'], 'bool');
function Option(text, value, defSel, sel) {
  const o = document.createElement('option');
  if (text !== undefined) o.textContent = text;
  if (value !== undefined) o.setAttribute('value', value);
  if (defSel) o.setAttribute('selected', '');
  hide(o, '_pendingSel', !!sel);
  return o;
}
Option.prototype = OPT;
hide(G, 'Option', Option);
reflect(FORM, ['action', 'method', 'target', 'enctype', 'encoding', 'acceptCharset', 'autocomplete', 'name', 'rel']);
reflect(FORM, ['noValidate'], 'bool');
getter(FORM, 'action', function () { return this.__resolved('action') || location.href; }, function (v) { this.setAttribute('action', v); });
getter(FORM, 'method', function () { return (this.getAttribute('method') || 'get').toLowerCase(); }, function (v) { this.setAttribute('method', v); });
getter(FORM, 'elements', function () {
  const e = hc([...this.querySelectorAll('input, select, textarea, button, fieldset, output, object')]);
  return new Proxy(e, { get(t, k) { if (typeof k === 'string' && !(k in t) && isNaN(+k)) return t.namedItem(k) || undefined; return t[k]; } });
});
getter(FORM, 'length', function () { return this.elements.length; });
FORM.submit = function () { X.formSubmit(this, null); };
FORM.requestSubmit = function (sub) { G.__requestSubmit(this, sub || null); };
FORM.reset = function () { if (G.__dispatch(this, 'reset', { bubbles: true, cancelable: true }))
  for (const e of this.elements) if ('defaultValue' in e && e.type !== 'submit') e.value = e.defaultValue; };
FORM.checkValidity = FORM.reportValidity = function () { return true; };
hide(G, '__requestSubmit', function (form, sub) {
  const ok = G.__dispatch(form, 'submit', { bubbles: true, cancelable: true, submitter: sub });
  if (ok) X.formSubmit(form, sub);
});
G.HTMLLabelElement && reflect(G.HTMLLabelElement.prototype, ['htmlFor']);
G.HTMLLabelElement && getter(G.HTMLLabelElement.prototype, 'htmlFor', function () { return this.getAttribute('for') || ''; }, function (v) { this.setAttribute('for', v); });
G.HTMLLabelElement && getter(G.HTMLLabelElement.prototype, 'control', function () { const f = this.getAttribute('for'); return f ? document.getElementById(f) : this.querySelector('input,select,textarea'); });

/* scripts, styles, links, meta, iframes, media */
const SCR = G.HTMLScriptElement.prototype;
getter(SCR, 'src', function () { return this.__resolved('src'); }, function (v) { this.setAttribute('src', String(v)); });
getter(SCR, 'text', function () { return this.textContent; }, function (v) { this.textContent = v; });
reflect(SCR, ['type', 'charset', 'crossOrigin', 'integrity', 'referrerPolicy', 'nonce', 'event', 'htmlFor']);
reflect(SCR, ['async', 'defer', 'noModule'], 'bool');
G.HTMLScriptElement.supports = t => t === 'classic' || t === 'module';
const LNK = G.HTMLLinkElement.prototype;
getter(LNK, 'href', function () { return this.__resolved('href'); }, function (v) { this.setAttribute('href', String(v)); });
reflect(LNK, ['rel', 'media', 'type', 'as', 'crossOrigin', 'integrity', 'hreflang', 'sizes']);
getter(LNK, 'relList', function () { return new DOMTokenList(this, 'rel'); });
getter(LNK, 'sheet', function () { return null; });
getter(G.HTMLStyleElement.prototype, 'sheet', function () { const el = this; return { cssRules: [], insertRule(r) { el.textContent += '\n' + r; return 0; }, deleteRule() {} }; });
reflect(G.HTMLStyleElement.prototype, ['media', 'type']);
reflect(G.HTMLMetaElement.prototype, ['name', 'content', 'httpEquiv', 'charset']);
getter(G.HTMLMetaElement.prototype, 'httpEquiv', function () { return this.getAttribute('http-equiv') || ''; });
const IFR = G.HTMLIFrameElement.prototype;
getter(IFR, 'src', function () { return this.__resolved('src'); }, function (v) { this.setAttribute('src', String(v)); });
reflect(IFR, ['name', 'allow', 'srcdoc', 'width', 'height', 'loading', 'referrerPolicy']);
getter(IFR, 'contentWindow', function () { return null; });
getter(IFR, 'contentDocument', function () { return null; });
const MED = HTMLMediaElement.prototype;
getter(MED, 'src', function () { return this.__resolved('src'); }, function (v) { this.setAttribute('src', String(v)); });
Object.assign(MED, { play() { return Promise.reject(new DOMException('No audio or video on this device', 'NotSupportedError')); },
  pause() {}, load() {}, canPlayType() { return ''; } });
for (const k of ['paused', 'ended']) getter(MED, k, function () { return true; });
for (const k of ['currentTime', 'duration', 'volume', 'playbackRate', 'readyState']) getter(MED, k, function () { return 0; }, function () {});
reflect(MED, ['muted', 'autoplay', 'loop', 'controls'], 'bool');
const TPL = G.HTMLTemplateElement.prototype;
getter(TPL, 'content', function () {
  if (!this._content) { const f = document.createDocumentFragment(); while (this.firstChild) f.appendChild(this.firstChild); hide(this, '_content', f); }
  return this._content;
});
const DET = G.HTMLDetailsElement.prototype;
reflect(DET, ['open'], 'bool');
const DLG = G.HTMLDialogElement.prototype;
reflect(DLG, ['open'], 'bool');
Object.assign(DLG, { show() { this.open = true; }, showModal() { this.open = true; }, close(v) { this.open = false; this.returnValue = v || ''; G.__dispatch(this, 'close'); } });
for (const [P, attrs] of [[G.HTMLTableCellElement.prototype, ['colSpan', 'rowSpan']], [G.HTMLOListElement.prototype, ['start']],
  [G.HTMLLIElement.prototype, ['value']], [G.HTMLProgressElement.prototype, ['max', 'value']]]) reflect(P, attrs, 'int');
G.HTMLTableElement.prototype.insertRow = function () { const r = document.createElement('tr'); (this.tBodies[0] || this).appendChild(r); return r; };
getter(G.HTMLTableElement.prototype, 'tBodies', function () { return hc([...this.children].filter(e => e.tagName === 'TBODY')); });
getter(G.HTMLTableElement.prototype, 'rows', function () { return hc([...this.querySelectorAll('tr')]); });
G.HTMLTableRowElement.prototype.insertCell = function () { const c = document.createElement('td'); this.appendChild(c); return c; };
getter(G.HTMLTableRowElement.prototype, 'cells', function () { return hc([...this.children].filter(e => /^T[DH]$/.test(e.tagName))); });

/* canvas */
const CNV = G.HTMLCanvasElement.prototype;
for (const k of ['width', 'height']) getter(CNV, k, function () {
  const v = parseInt(this.getAttribute(k), 10); return isNaN(v) || v < 0 ? (k === 'width' ? 300 : 150) : v;
}, function (v) { this.setAttribute(k, String(Math.max(0, v | 0))); X.canvasResize(this); });
function CanvasRenderingContext2D() { illegal(); }
CanvasRenderingContext2D.prototype = X.Context2DProto;
hide(CanvasRenderingContext2D.prototype, 'constructor', CanvasRenderingContext2D);
hide(G, 'CanvasRenderingContext2D', CanvasRenderingContext2D);
CNV.getContext = function (type) {
  if (type === '2d') return X.canvasContext(this, CanvasRenderingContext2D.prototype);
  return null;                                      /* no WebGL on this device */
};
CNV.toDataURL = function () { return X.canvasDataURL(this); };
CNV.toBlob = function (cb) {
  const u = this.toDataURL(); const b = atob(u.split(',')[1] || ''); const a = new Uint8Array(b.length);
  for (let i = 0; i < b.length; i++) a[i] = b.charCodeAt(i);
  setTimeout(() => cb(new Blob([a], { type: 'image/png' })), 0);
};
CNV.captureStream = undefined;
const C2 = CanvasRenderingContext2D.prototype;
class CanvasGradient {
  constructor(g) { hide(this, '__grad', g); hide(this, '__stops', []); }
  addColorStop(o, c) { if (!(o >= 0 && o <= 1)) throw new DOMException('offset out of range', 'IndexSizeError'); this.__stops.push([o, String(c)]); this.__stops.sort((a, b) => a[0] - b[0]); }
}
class CanvasPattern { setTransform() {} }
hide(G, 'CanvasGradient', CanvasGradient);
hide(G, 'CanvasPattern', CanvasPattern);
const FS = Symbol('fill'), SS = Symbol('stroke');
for (const [name, sym] of [['fillStyle', FS], ['strokeStyle', SS]])
  getter(C2, name, function () { return this[sym] || this['__' + name]; },
    function (v) { if (v && typeof v === 'object') { hide(this, sym, v); } else hide(this, sym, undefined); this['__' + name] = v; });
Object.assign(C2, {
  createLinearGradient(x0, y0, x1, y1) { return new CanvasGradient([1, x0, y0, 0, x1, y1, 0]); },
  createRadialGradient(x0, y0, r0, x1, y1, r1) { return new CanvasGradient([2, x0, y0, r0, x1, y1, r1]); },
  createConicGradient(a, x, y) { return new CanvasGradient([1, x, y, 0, x + 1, y, 0]); },
  createPattern() { return new CanvasPattern(); },
  getImageData(x, y, w, h) { return new ImageData(new Uint8ClampedArray(this.__getImageData(x, y, w, h)), Math.abs(w | 0), Math.abs(h | 0)); },
  putImageData(img, dx, dy) { this.__putImageData(img.data, img.width, img.height, dx, dy); },
  createImageData(w, h) { if (typeof w === 'object') { h = w.height; w = w.width; } return new ImageData(w, h); },
  getTransform() { const m = this.__getTransform(); return new DOMMatrix(m); },
  getContextAttributes() { return { alpha: true, desynchronized: false, colorSpace: 'srgb', willReadFrequently: false }; },
  getLineDash() { return []; },
  isPointInStroke() { return false; },
  reset() { this.resetTransform(); this.clearRect(0, 0, this.canvas.width, this.canvas.height); this.beginPath(); },
});
for (const k of ['lineCap', 'lineJoin', 'direction', 'fontKerning', 'imageSmoothingQuality', 'filter', 'letterSpacing', 'wordSpacing'])
  getter(C2, k, function () { return this['_' + k] ?? ({ lineCap: 'butt', lineJoin: 'miter', direction: 'ltr', fontKerning: 'auto', imageSmoothingQuality: 'low', filter: 'none', letterSpacing: '0px', wordSpacing: '0px' })[k]; },
    function (v) { hide(this, '_' + k, String(v)); });
for (const k of ['miterLimit', 'lineDashOffset', 'shadowBlur', 'shadowOffsetX', 'shadowOffsetY'])
  getter(C2, k, function () { return this['_' + k] ?? (k === 'miterLimit' ? 10 : 0); }, function (v) { hide(this, '_' + k, +v); });
getter(C2, 'shadowColor', function () { return this._sc || 'rgba(0, 0, 0, 0)'; }, function (v) { hide(this, '_sc', String(v)); });
getter(C2, 'imageSmoothingEnabled', function () { return this._ise ?? true; }, function (v) { hide(this, '_ise', !!v); });
class ImageData {
  constructor(a, b, c) {
    if (a instanceof Uint8ClampedArray) { this.data = a; this.width = b; this.height = c || (a.length / 4 / b); }
    else { this.width = a; this.height = b; this.data = new Uint8ClampedArray(a * b * 4); }
    this.colorSpace = 'srgb';
  }
}
hide(G, 'ImageData', ImageData);
class DOMMatrix {
  constructor(m) {
    m = Array.isArray(m) ? m : [1, 0, 0, 1, 0, 0];
    [this.a, this.b, this.c, this.d, this.e, this.f] = m;
    this.is2D = true;
  }
  get isIdentity() { return this.a === 1 && this.b === 0 && this.c === 0 && this.d === 1 && this.e === 0 && this.f === 0; }
  get m11() { return this.a; } get m12() { return this.b; } get m21() { return this.c; } get m22() { return this.d; }
  get m41() { return this.e; } get m42() { return this.f; }
  multiply(o) { return new DOMMatrix([this.a * o.a + this.c * o.b, this.b * o.a + this.d * o.b, this.a * o.c + this.c * o.d,
    this.b * o.c + this.d * o.d, this.a * o.e + this.c * o.f + this.e, this.b * o.e + this.d * o.f + this.f]); }
  translate(x = 0, y = 0) { return this.multiply(new DOMMatrix([1, 0, 0, 1, x, y])); }
  scale(s = 1, t) { return this.multiply(new DOMMatrix([s, 0, 0, t ?? s, 0, 0])); }
  inverse() { const det = this.a * this.d - this.b * this.c; return new DOMMatrix([this.d / det, -this.b / det, -this.c / det, this.a / det,
    (this.c * this.f - this.d * this.e) / det, (this.b * this.e - this.a * this.f) / det]); }
  transformPoint(p) { p = p || {}; const x = p.x || 0, y = p.y || 0; return { x: this.a * x + this.c * y + this.e, y: this.b * x + this.d * y + this.f, z: 0, w: 1 }; }
  toString() { return `matrix(${this.a}, ${this.b}, ${this.c}, ${this.d}, ${this.e}, ${this.f})`; }
}
hide(G, 'DOMMatrix', DOMMatrix);
hide(G, 'DOMMatrixReadOnly', DOMMatrix);
hide(G, 'DOMPoint', class DOMPoint { constructor(x = 0, y = 0, z = 0, w = 1) { Object.assign(this, { x, y, z, w }); } });
hide(G, 'OffscreenCanvas', class OffscreenCanvas {
  constructor(w, h) { const c = document.createElement('canvas'); c.width = w; c.height = h; hide(this, '_c', c); }
  get width() { return this._c.width; } set width(v) { this._c.width = v; }
  get height() { return this._c.height; } set height(v) { this._c.height = v; }
  getContext(t) { return this._c.getContext(t); }
  convertToBlob() { return new Promise(r => this._c.toBlob(r)); }
});

class DOMException extends Error {
  constructor(message = '', name = 'Error') { super(message); this.name = name; this.code = { IndexSizeError: 1, NotFoundError: 8,
    NotSupportedError: 9, InvalidStateError: 11, SyntaxError: 12, SecurityError: 18, NetworkError: 19, AbortError: 20,
    TimeoutError: 23, QuotaExceededError: 22, DataCloneError: 25 }[name] || 0; }
}
hide(G, 'DOMException', DOMException);

/* ---- Document */
const DP = Document.prototype;
let readyState = 'loading';
hide(G, '__setReadyState', s => { readyState = s; G.__dispatch(document, 'readystatechange', { bubbles: false, cancelable: false }); });
Object.defineProperties(DP, {
  documentElement: { get() { return this.__documentElement; }, configurable: true },
  head: { get() { return this.__head; }, configurable: true },
  body: { get() { return this.__body; }, set(b) { if (b && b !== this.body) this.documentElement.replaceChild(b, this.body); }, configurable: true },
  title: { get() { return X.title(); }, set(v) { X.title(String(v)); }, configurable: true },
  cookie: { get() { return X.cookie(); }, set(v) { X.setCookie(String(v)); }, configurable: true },
  readyState: { get() { return readyState; }, configurable: true },
  URL: { get() { return X.location(); }, configurable: true },
  documentURI: { get() { return X.location(); }, configurable: true },
  domain: { get() { return location.hostname; }, set() {}, configurable: true },
  referrer: { get() { return X.referrer(); }, configurable: true },
  location: { get() { return location; }, set(v) { location.href = v; }, configurable: true },
  defaultView: { get() { return G; }, configurable: true },
  characterSet: { get() { return 'UTF-8'; }, configurable: true },
  charset: { get() { return 'UTF-8'; }, configurable: true },
  inputEncoding: { get() { return 'UTF-8'; }, configurable: true },
  contentType: { get() { return 'text/html'; }, configurable: true },
  compatMode: { get() { return 'CSS1Compat'; }, configurable: true },
  visibilityState: { get() { return 'visible'; }, configurable: true },
  hidden: { get() { return false; }, configurable: true },
  currentScript: { get() { return this.__currentScript(); }, configurable: true },
  activeElement: { get() { return this.__active || this.body; }, configurable: true },
  scrollingElement: { get() { return this.documentElement; }, configurable: true },
  forms: { get() { return hc([...this.querySelectorAll('form')]); }, configurable: true },
  images: { get() { return hc([...this.querySelectorAll('img')]); }, configurable: true },
  links: { get() { return hc([...this.querySelectorAll('a[href], area[href]')]); }, configurable: true },
  scripts: { get() { return hc([...this.querySelectorAll('script')]); }, configurable: true },
  styleSheets: { get() { return []; }, configurable: true },
  lastModified: { get() { return new Date().toLocaleString(); }, configurable: true },
  designMode: { get() { return 'off'; }, set() {}, configurable: true },
  dir: { get() { return this.documentElement.getAttribute('dir') || ''; }, configurable: true },
  doctype: { get() { return { name: 'html', publicId: '', systemId: '', nodeType: 10 }; }, configurable: true },
  fullscreenElement: { get() { return null; }, configurable: true },
  fullscreenEnabled: { get() { return false; }, configurable: true },
  pictureInPictureEnabled: { get() { return false; }, configurable: true },
  timeline: { get() { return { currentTime: X.perfNow() }; }, configurable: true },
  fonts: { get() { return FONTS; }, configurable: true },
  implementation: { get() { return IMPL; }, configurable: true },
  adoptedStyleSheets: { get() { return []; }, set() {}, configurable: true },
});
const FONTS = { ready: Promise.resolve(), status: 'loaded', check() { return true; }, load() { return Promise.resolve([]); },
  add() {}, delete() {}, forEach() {}, addEventListener() {}, removeEventListener() {}, size: 0 };
FONTS.ready = Promise.resolve(FONTS);
hide(G, 'FontFace', class FontFace { constructor(f) { this.family = f; this.status = 'loaded'; } load() { return Promise.resolve(this); } });
const IMPL = { hasFeature() { return true; },
  createHTMLDocument() { const d = document.createElement('html'); d.body = d; d.head = d; return d; },
  createDocumentType(n) { return { name: n, nodeType: 10 }; } };
Object.assign(DP, {
  createElement(t, o) { const e = this.__createElement(String(t).toLowerCase()); if (o && o.is) e.setAttribute('is', o.is); return e; },
  createElementNS(ns, t) { return this.__createElement(ns, String(t)); },
  createTextNode(s) { return this.__createTextNode(String(s)); },
  createComment(s) { return this.__createComment(String(s ?? '')); },
  createDocumentFragment() { return this.__createDocumentFragment(); },
  createCDATASection(s) { return this.__createTextNode(String(s)); },
  createProcessingInstruction() { return this.__createComment(''); },
  createAttribute(n) { return { name: n, value: '' }; },
  createEvent(type) {
    const C = { mouseevent: MouseEvent, mouseevents: MouseEvent, keyboardevent: KeyboardEvent, customevent: CustomEvent,
      uievent: UIEvent, uievents: UIEvent, messageevent: MessageEvent, focusevent: FocusEvent }[String(type).toLowerCase()] || Event;
    return new C('');
  },
  createRange() { return new Range(); },
  createTreeWalker(root, what, filter) { return new TreeWalker(root, what, filter); },
  createNodeIterator(root, what, filter) { return new TreeWalker(root, what, filter); },
  getElementById(id) { return this.__getElementById(String(id)); },
  getElementsByName(n) { return nl([...this.querySelectorAll('[name="' + String(n).replace(/"/g, '\\"') + '"]')]); },
  write(...a) { this.__write(a.join('')); },
  writeln(...a) { this.__write(a.join('') + '\n'); },
  open() { return this; }, close() {},
  hasFocus() { return true; },
  execCommand() { return false; },
  queryCommandSupported() { return false; },
  elementFromPoint() { return this.body; },
  elementsFromPoint() { return [this.body]; },
  getSelection() { return G.getSelection(); },
  exitFullscreen() { return Promise.resolve(); },
  importNode(n, deep) { return n.cloneNode(deep); },
  adoptNode(n) { if (n.parentNode) n.parentNode.removeChild(n); return n; },
  startViewTransition(cb) { const p = Promise.resolve().then(() => cb && cb()); return { finished: p, ready: p, updateCallbackDone: p, skipTransition() {} }; },
});
class Range {
  setStart() {} setEnd() {} setStartBefore() {} setEndAfter() {} selectNode() {} selectNodeContents() {} collapse() {}
  getBoundingClientRect() { return new DOMRect(); } getClientRects() { return []; } cloneRange() { return new Range(); }
  createContextualFragment(html) { const t = document.createElement('div'); t.innerHTML = html; const f = document.createDocumentFragment();
    while (t.firstChild) f.appendChild(t.firstChild); return f; }
  deleteContents() {} detach() {} toString() { return ''; }
}
hide(G, 'Range', Range);
class TreeWalker {
  constructor(root, what = 0xFFFFFFFF, filter = null) { this.root = root; this.whatToShow = what; this.filter = filter; this.currentNode = root; }
  _ok(n) {
    const bit = 1 << (n.nodeType - 1);
    if (!(this.whatToShow & bit)) return false;
    const f = this.filter && (this.filter.acceptNode || this.filter);
    return !f || typeof f !== 'function' || f.call(this.filter, n) === 1;
  }
  nextNode() {
    let n = this.currentNode;
    for (;;) {
      if (n.firstChild) n = n.firstChild;
      else { while (n && n !== this.root && !n.nextSibling) n = n.parentNode; if (!n || n === this.root) return null; n = n.nextSibling; }
      if (this._ok(n)) return (this.currentNode = n);
    }
  }
  firstChild() { const c = this.currentNode.firstChild; return c ? (this.currentNode = c) : null; }
  parentNode() { const p = this.currentNode.parentNode; return p && p !== this.root.parentNode ? (this.currentNode = p) : null; }
  nextSibling() { const s = this.currentNode.nextSibling; return s ? (this.currentNode = s) : null; }
  previousNode() { return null; }
}
hide(G, 'TreeWalker', TreeWalker);
hide(G, 'NodeFilter', { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1, SHOW_TEXT: 4, SHOW_COMMENT: 128 });
const selection = { rangeCount: 0, isCollapsed: true, type: 'None', anchorNode: null, focusNode: null,
  removeAllRanges() {}, addRange() {}, getRangeAt() { return new Range(); }, toString() { return ''; }, collapse() {}, empty() {} };
hide(G, 'getSelection', () => selection);

/* DOMParser: a detached tree that answers the usual document questions */
class DOMParser {
  parseFromString(text, type) {
    const root = document.createElement('html');
    root.innerHTML = /<html[\s>]/i.test(text) ? String(text).replace(/^[\s\S]*?<html[^>]*>/i, '').replace(/<\/html>[\s\S]*$/i, '') : String(text);
    let head = root.querySelector('head'), body = root.querySelector('body');
    if (!body) { body = document.createElement('body'); while (root.firstChild && root.firstChild !== head) body.appendChild(root.firstChild); root.appendChild(body); }
    if (!head) { head = document.createElement('head'); root.insertBefore(head, root.firstChild); }
    const doc = Object.create(HTMLDocument.prototype);
    const fwd = ['querySelector', 'querySelectorAll', 'getElementsByTagName', 'getElementsByClassName'];
    for (const f of fwd) hide(doc, f, (...a) => root[f](...a));
    Object.defineProperties(doc, {
      documentElement: { value: root }, head: { value: head }, body: { value: body },
      title: { get: () => { const t = root.querySelector('title'); return t ? t.textContent : ''; } },
      nodeType: { value: 9 }, readyState: { value: 'complete' }, contentType: { value: type || 'text/html' },
      firstChild: { value: root }, childNodes: { get: () => [root] }, children: { get: () => [root] },
    });
    hide(doc, 'getElementById', id => root.querySelector('#' + CSS.escape(id)));
    hide(doc, 'createElement', t => document.createElement(t));
    hide(doc, 'createTextNode', t => document.createTextNode(t));
    return doc;
  }
}
hide(G, 'DOMParser', DOMParser);
hide(G, 'XMLSerializer', class XMLSerializer { serializeToString(n) { return n.outerHTML ?? (n.documentElement ? n.documentElement.outerHTML : n.textContent); } });

/* ------------------------------------------------------------ window */

const scr = X.screen();
const screenObj = { width: scr.width, height: scr.height, availWidth: scr.width, availHeight: scr.height, availLeft: 0, availTop: 0,
  colorDepth: 24, pixelDepth: 24, orientation: { type: 'portrait-primary', angle: 0, addEventListener() {}, removeEventListener() {}, lock() { return Promise.reject(new DOMException('', 'NotSupportedError')); } },
  isExtended: false };
hide(G, 'Screen', function Screen() { illegal(); });
Object.setPrototypeOf(screenObj, G.Screen.prototype);
for (const [k, v] of Object.entries({ screen: screenObj, innerWidth: scr.innerWidth, innerHeight: scr.innerHeight,
  outerWidth: scr.innerWidth, outerHeight: scr.innerHeight, devicePixelRatio: scr.dpr, scrollX: 0, scrollY: 0, pageXOffset: 0,
  pageYOffset: 0, screenX: 0, screenY: 0, screenLeft: 0, screenTop: 0, name: '', closed: false, length: 0, opener: null,
  frameElement: null, origin: '', isSecureContext: false, status: '', defaultStatus: '', locationbar: { visible: true },
  menubar: { visible: false }, toolbar: { visible: false }, statusbar: { visible: false }, personalbar: { visible: false },
  scrollbars: { visible: false }, visualViewport: { width: scr.innerWidth, height: scr.innerHeight, scale: 1, offsetLeft: 0,
    offsetTop: 0, pageLeft: 0, pageTop: 0, addEventListener() {}, removeEventListener() {} } })) hide(G, k, v);
Object.assign(G, {});
const noop = () => {};
for (const k of ['scroll', 'scrollTo', 'scrollBy', 'focus', 'blur', 'close', 'stop', 'print', 'moveTo', 'moveBy', 'resizeTo', 'resizeBy', 'captureEvents', 'releaseEvents'])
  hide(G, k, noop);
hide(G, 'alert', m => X.console.log('alert: ' + m));
hide(G, 'confirm', m => { X.console.log('confirm: ' + m); return true; });
hide(G, 'prompt', m => { X.console.log('prompt: ' + m); return null; });
hide(G, 'open', (u) => { if (u) location.assign(u); return G; });
hide(G, 'postMessage', (data, origin) => { setTimeout(() => dispatch(G, new MessageEvent('message', { data, origin: location.origin, source: G })), 0); });
hide(G, 'getComputedStyle', function (el) {
  if (!el || el.nodeType !== 1) throw new TypeError('getComputedStyle: not an Element');
  const base = { getPropertyValue: k => el.__computed(String(k).toLowerCase()), getPropertyPriority: () => '', item: () => '',
    length: 0, cssText: '', setProperty() { throw new DOMException('read-only', 'NoModificationAllowedError'); }, removeProperty() { return ''; } };
  Object.setPrototypeOf(base, CSSStyleDeclaration.prototype);
  return new Proxy(base, { get(t, k) { if (typeof k === 'symbol' || k in t) return t[k]; return el.__computed(camel2kebab(k)); } });
});
hide(G, 'matchMedia', function (q) {
  q = String(q);
  return { matches: X.matchMedia(q), media: q, onchange: null, addListener() {}, removeListener() {},
    addEventListener() {}, removeEventListener() {}, dispatchEvent() { return true; } };
});

/* timers */
hide(G, '__runTimer', function (fn, args) {
  if (typeof fn === 'function') fn.apply(G, args || []); else (0, eval)(String(fn));
});
hide(G, 'setTimeout', (fn, ms, ...a) => X.setTimer(fn, +ms || 0, false, a.length ? a : undefined));
hide(G, 'setInterval', (fn, ms, ...a) => X.setTimer(fn, +ms || 0, true, a.length ? a : undefined));
hide(G, 'clearTimeout', id => X.clearTimer(id));
hide(G, 'clearInterval', id => X.clearTimer(id));
hide(G, 'requestAnimationFrame', fn => X.setTimer(() => fn(X.perfNow()), 16, false, undefined, true));
hide(G, 'cancelAnimationFrame', id => X.clearTimer(id));
hide(G, 'requestIdleCallback', fn => X.setTimer(() => fn({ didTimeout: false, timeRemaining: () => 20 }), 50, false));
hide(G, 'cancelIdleCallback', id => X.clearTimer(id));
hide(G, 'queueMicrotask', fn => { Promise.resolve().then(fn).catch(report); });
hide(G, 'structuredClone', v => v === undefined ? undefined : JSON.parse(JSON.stringify(v)));
hide(G, 'reportError', report);

/* performance */
const timeOrigin = Date.now() - X.perfNow();
const perfEntries = [];
const performance = {
  timeOrigin, now: () => X.perfNow(),
  mark(name, o) { const e = { name, entryType: 'mark', startTime: o && o.startTime || X.perfNow(), duration: 0, detail: o && o.detail || null }; perfEntries.push(e); return e; },
  measure(name, a, b) { const e = { name, entryType: 'measure', startTime: 0, duration: X.perfNow() }; perfEntries.push(e); return e; },
  getEntries: () => perfEntries.slice(), getEntriesByType: t => perfEntries.filter(e => e.entryType === t),
  getEntriesByName: n => perfEntries.filter(e => e.name === n), clearMarks() {}, clearMeasures() {}, clearResourceTimings() {},
  setResourceTimingBufferSize() {}, toJSON() { return { timeOrigin }; }, addEventListener() {}, removeEventListener() {},
  timing: { navigationStart: timeOrigin, fetchStart: timeOrigin, responseEnd: timeOrigin, domLoading: timeOrigin,
    domInteractive: timeOrigin, domContentLoadedEventEnd: timeOrigin, loadEventEnd: timeOrigin, loadEventStart: timeOrigin },
  navigation: { type: 0, redirectCount: 0 }, eventCounts: new Map(),
};
hide(G, 'performance', performance);
hide(G, 'PerformanceObserver', class PerformanceObserver { constructor(cb) {} observe() {} disconnect() {} takeRecords() { return []; } });
G.PerformanceObserver.supportedEntryTypes = [];

/* ------------------------------------------------------------ encoding */

const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
hide(G, 'btoa', function (s) {
  s = String(s);
  let o = '';
  for (let i = 0; i < s.length; i += 3) {
    const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
    if (a > 255 || b > 255 || c > 255) throw new DOMException('characters outside Latin1', 'InvalidCharacterError');
    const v = (a << 16) | ((b || 0) << 8) | (c || 0);
    o += B64[v >> 18 & 63] + B64[v >> 12 & 63] + (i + 1 < s.length ? B64[v >> 6 & 63] : '=') + (i + 2 < s.length ? B64[v & 63] : '=');
  }
  return o;
});
hide(G, 'atob', function (s) {
  s = String(s).replace(/[\t\n\f\r ]/g, '');
  if (s.length % 4 === 0) s = s.replace(/==?$/, '');
  if (s.length % 4 === 1 || /[^A-Za-z0-9+/]/.test(s)) throw new DOMException('not correctly encoded', 'InvalidCharacterError');
  let o = '', buf = 0, bits = 0;
  for (const ch of s) { buf = (buf << 6) | B64.indexOf(ch); bits += 6; if (bits >= 8) { bits -= 8; o += String.fromCharCode((buf >> bits) & 255); } }
  return o;
});
class TextEncoder {
  get encoding() { return 'utf-8'; }
  encode(s = '') { return new Uint8Array(X.utf8Encode(String(s))); }
  encodeInto(s, dest) { const b = this.encode(s); const n = Math.min(b.length, dest.length); dest.set(b.subarray(0, n)); return { read: s.length, written: n }; }
}
class TextDecoder {
  constructor(label = 'utf-8', opts) { this.encoding = String(label).toLowerCase().replace('utf8', 'utf-8'); this.fatal = !!(opts && opts.fatal); this.ignoreBOM = false; }
  decode(b) {
    if (b === undefined) return '';
    if (this.encoding === 'utf-16le') { const u = new Uint8Array(b.buffer || b, b.byteOffset || 0, b.byteLength); let s = ''; for (let i = 0; i + 1 < u.length; i += 2) s += String.fromCharCode(u[i] | u[i + 1] << 8); return s; }
    if (/latin1|iso-8859-1|windows-1252|ascii/.test(this.encoding)) { const u = new Uint8Array(b.buffer || b, b.byteOffset || 0, b.byteLength); let s = ''; for (const c of u) s += String.fromCharCode(c); return s; }
    let s = X.utf8Decode(b);
    if (s.charCodeAt(0) === 0xFEFF) s = s.slice(1);
    return s;
  }
}
hide(G, 'TextEncoder', TextEncoder);
hide(G, 'TextDecoder', TextDecoder);

/* ------------------------------------------------------------ URL */

const encQ = s => encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase());
const decQ = s => { try { return decodeURIComponent(s.replace(/\+/g, ' ')); } catch (e) { return s; } };
class URLSearchParams {
  constructor(init = '') {
    hide(this, '_l', []);
    hide(this, '_u', null);
    if (init instanceof URLSearchParams) this._l = init._l.map(p => p.slice());
    else if (typeof init === 'object' && init !== null) {
      if (Symbol.iterator in init) for (const [k, v] of init) this._l.push([String(k), String(v)]);
      else for (const k of Object.keys(init)) this._l.push([k, String(init[k])]);
    } else {
      const s = String(init).replace(/^\?/, '');
      if (s) for (const part of s.split('&')) { if (!part) continue; const i = part.indexOf('='); this._l.push(i < 0 ? [decQ(part), ''] : [decQ(part.slice(0, i)), decQ(part.slice(i + 1))]); }
    }
  }
  _up() { if (this._u) { const q = this.toString(); this._u._search = q ? '?' + q : ''; } }
  get size() { return this._l.length; }
  append(k, v) { this._l.push([String(k), String(v)]); this._up(); }
  delete(k, v) { this._l = this._l.filter(p => !(p[0] === String(k) && (v === undefined || p[1] === String(v)))); this._up(); }
  get(k) { const p = this._l.find(p => p[0] === String(k)); return p ? p[1] : null; }
  getAll(k) { return this._l.filter(p => p[0] === String(k)).map(p => p[1]); }
  has(k, v) { return this._l.some(p => p[0] === String(k) && (v === undefined || p[1] === String(v))); }
  set(k, v) { k = String(k); const i = this._l.findIndex(p => p[0] === k); if (i < 0) this._l.push([k, String(v)]);
    else { this._l[i][1] = String(v); this._l = this._l.filter((p, j) => j <= i || p[0] !== k); } this._up(); }
  sort() { this._l.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0); this._up(); }
  forEach(f, t) { for (const [k, v] of this._l) f.call(t, v, k, this); }
  keys() { return this._l.map(p => p[0])[Symbol.iterator](); }
  values() { return this._l.map(p => p[1])[Symbol.iterator](); }
  entries() { return this._l.map(p => p.slice())[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
  toString() { return this._l.map(([k, v]) => encQ(k) + '=' + encQ(v)).join('&'); }
}
hide(G, 'URLSearchParams', URLSearchParams);
const DEFAULT_PORT = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21' };
const blobStore = new Map();
class URL {
  constructor(url, base) {
    url = String(url);
    let abs = null;
    if (/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(url) && base === undefined) abs = url;
    else if (base !== undefined) { const b = base instanceof URL ? base.href : String(base); if (!/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(b)) throw new TypeError('Invalid base URL'); abs = /^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(url) ? url : X.resolve(b, url); }
    if (!abs) throw new TypeError("Failed to construct 'URL': Invalid URL");
    const m = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(\/\/(?:([^:@\/]*)(?::([^@\/]*))?@)?(\[[^\]]+\]|[^:\/?#]*)(?::(\d*))?)?([^?#]*)(\?[^#]*)?(#.*)?$/.exec(abs.trim());
    if (!m) throw new TypeError("Failed to construct 'URL': Invalid URL");
    hide(this, '_protocol', m[1].toLowerCase());
    hide(this, '_special', !!DEFAULT_PORT[this._protocol] || this._protocol === 'file:');
    if (this._special && !m[2] && this._protocol !== 'file:') throw new TypeError("Failed to construct 'URL': Invalid URL");
    hide(this, '_user', m[3] || ''); hide(this, '_pass', m[4] || '');
    hide(this, '_hostname', (m[5] || '').toLowerCase());
    hide(this, '_port', m[6] && m[6] !== DEFAULT_PORT[this._protocol] ? m[6] : '');
    let path = m[7] || '';
    if (this._special && !path) path = '/';
    hide(this, '_pathname', path.replace(/ /g, '%20'));
    hide(this, '_search', m[8] && m[8] !== '?' ? m[8] : '');
    hide(this, '_hash', m[9] && m[9] !== '#' ? m[9] : '');
    hide(this, '_hasAuthority', !!m[2]);
    hide(this, '_sp', null);
  }
  get protocol() { return this._protocol; } set protocol(v) { v = String(v).replace(/:?$/, ':').toLowerCase(); if (/^[a-z][a-z0-9+.-]*:$/.test(v)) this._protocol = v; }
  get username() { return this._user; } set username(v) { this._user = encodeURIComponent(v); }
  get password() { return this._pass; } set password(v) { this._pass = encodeURIComponent(v); }
  get hostname() { return this._hostname; } set hostname(v) { this._hostname = String(v).toLowerCase(); }
  get port() { return this._port; } set port(v) { v = String(v); this._port = v === DEFAULT_PORT[this._protocol] ? '' : v.replace(/\D.*$/, ''); }
  get host() { return this._hostname + (this._port ? ':' + this._port : ''); }
  set host(v) { const m = /^([^:]*)(?::(\d*))?$/.exec(String(v)); if (m) { this.hostname = m[1]; if (m[2] !== undefined) this.port = m[2]; } }
  get origin() { return this._special && this._protocol !== 'file:' ? this._protocol + '//' + this.host : (this._protocol === 'blob:' ? (() => { try { return new URL(this._pathname).origin; } catch (e) { return 'null'; } })() : 'null'); }
  get pathname() { return this._pathname; } set pathname(v) { v = String(v); this._pathname = (this._special && !v.startsWith('/') ? '/' : '') + v.replace(/[ "<>`#?{}]/g, encodeURIComponent); }
  get search() { return this._search; } set search(v) { v = String(v); this._search = v && v !== '?' ? (v[0] === '?' ? v : '?' + v) : ''; if (this._sp) { this._sp._l = new URLSearchParams(this._search)._l; } }
  get searchParams() { if (!this._sp) { this._sp = new URLSearchParams(this._search); this._sp._u = this; } return this._sp; }
  get hash() { return this._hash; } set hash(v) { v = String(v); this._hash = v && v !== '#' ? (v[0] === '#' ? v : '#' + v) : ''; }
  get href() {
    const auth = this._user ? this._user + (this._pass ? ':' + this._pass : '') + '@' : '';
    return this._protocol + (this._hasAuthority ? '//' + auth + this.host : '') + this._pathname + this._search + this._hash;
  }
  set href(v) { const u = new URL(v); for (const k of Object.getOwnPropertyNames(u)) this[k] = u[k]; }
  toString() { return this.href; }
  toJSON() { return this.href; }
  static canParse(u, b) { try { new URL(u, b); return true; } catch (e) { return false; } }
  static parse(u, b) { try { return new URL(u, b); } catch (e) { return null; } }
  static createObjectURL(blob) { const u = 'blob:' + location.origin + '/' + crypto.randomUUID(); blobStore.set(u, blob); return u; }
  static revokeObjectURL(u) { blobStore.delete(u); }
}
hide(G, 'URL', URL);
hide(G, 'webkitURL', URL);

/* ------------------------------------------------------------ location, history */

function loc() { return new URL(X.location()); }
const location = {};
for (const p of ['href', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin'])
  Object.defineProperty(location, p, {
    get() { return loc()[p]; },
    set(v) {
      if (p === 'origin') return;
      const u = loc();
      if (p === 'href') { location.assign(v); return; }
      const oldHash = u.hash;
      u[p] = v;
      if (p === 'hash') { const old = X.location(); X.navigate(u.href); if (u.hash !== oldHash) setTimeout(() => dispatch(G, new HashChangeEvent('hashchange', { oldURL: old, newURL: u.href })), 0); }
      else X.navigate(u.href);
    }, enumerable: true, configurable: true });
Object.assign(location, {
  assign(u) {
    const old = X.location();
    const target = X.resolve(old, String(u)) || String(u);
    if (/^javascript:/i.test(target)) { try { (0, eval)(decodeURIComponent(target.slice(11))); } catch (e) { report(e); } return; }
    if (X.navigate(target) === false) setTimeout(() => dispatch(G, new HashChangeEvent('hashchange', { oldURL: old, newURL: target })), 0);
  },
  replace(u) { X.navigate(X.resolve(X.location(), String(u)) || String(u), true); },
  reload() { X.navigate(X.location().replace(/#.*$/, ''), true); },
  toString() { return X.location(); },
  ancestorOrigins: [],
});
Object.defineProperty(location, Symbol.toStringTag, { value: 'Location' });
Object.defineProperty(G, 'location', { get() { return location; }, set(v) { location.assign(v); }, configurable: true });
let histState = null;
const history = {
  get length() { return 1; }, get state() { return histState; }, scrollRestoration: 'auto',
  pushState(s, t, u) { histState = s; X.historyUrl(u); }, replaceState(s, t, u) { histState = s; X.historyUrl(u); },
  back() {}, forward() {}, go() {},
};
hide(G, 'history', history);

/* ------------------------------------------------------------ navigator */

const UA = X.ua();
const chrome = /Chrome\/(\d+)/.exec(UA);
const platform = /Android/.test(UA) ? 'Linux armv7l' : /Windows/.test(UA) ? 'Win32' : /Mac OS X|Macintosh/.test(UA) ? 'MacIntel'
  : /iPhone|iPad/.test(UA) ? 'iPhone' : /x86_64/.test(UA) ? 'Linux x86_64' : 'Linux armv7l';
const arrLike = (a, kind) => { a.item = i => a[i] || null; a.namedItem = () => null; a.refresh = noop; return a; };
const navigator = {
  userAgent: UA, appVersion: UA.replace(/^Mozilla\//, ''), appName: 'Netscape', appCodeName: 'Mozilla', product: 'Gecko',
  productSub: chrome ? '20030107' : '20100101', vendor: chrome ? 'Google Inc.' : '', vendorSub: '', platform,
  language: 'en-US', languages: Object.freeze(['en-US', 'en']), onLine: true, cookieEnabled: true, doNotTrack: null,
  hardwareConcurrency: 1, deviceMemory: 0.5, maxTouchPoints: 4, webdriver: false, pdfViewerEnabled: false,
  plugins: arrLike([]), mimeTypes: arrLike([]), javaEnabled: () => false,
  sendBeacon(u, d) { fetch(u, { method: 'POST', body: d, keepalive: true }).catch(noop); return true; },
  clipboard: { writeText: () => Promise.resolve(), readText: () => Promise.resolve(''), write: () => Promise.resolve(), read: () => Promise.resolve([]) },
  permissions: { query: d => Promise.resolve({ state: d && d.name === 'notifications' ? 'denied' : 'prompt', onchange: null, addEventListener() {} }) },
  connection: { effectiveType: '4g', downlink: 10, rtt: 100, saveData: false, type: 'wifi', addEventListener() {}, removeEventListener() {} },
  storage: { estimate: () => Promise.resolve({ quota: 5 << 20, usage: 0 }), persist: () => Promise.resolve(false), persisted: () => Promise.resolve(false) },
  locks: { request: (n, o, cb) => Promise.resolve((cb || o)({ name: n })), query: () => Promise.resolve({ held: [], pending: [] }) },
  vibrate: () => false, share: () => Promise.reject(new DOMException('', 'NotAllowedError')), canShare: () => false,
  getGamepads: () => [], registerProtocolHandler: noop,
};
if (chrome) {
  const brands = [{ brand: 'Chromium', version: chrome[1] }, { brand: 'Not_A Brand', version: '24' }, { brand: 'Google Chrome', version: chrome[1] }];
  navigator.userAgentData = { brands, mobile: /Mobile/.test(UA), platform: /Android/.test(UA) ? 'Android' : /Windows/.test(UA) ? 'Windows' : /Mac/.test(UA) ? 'macOS' : 'Linux',
    getHighEntropyValues: () => Promise.resolve({ brands, mobile: /Mobile/.test(UA), platform: navigator.userAgentData.platform, architecture: 'arm', bitness: '32',
      model: '', platformVersion: '', uaFullVersion: chrome[1] + '.0.0.0', fullVersionList: brands }), toJSON() { return { brands, mobile: this.mobile, platform: this.platform }; } };
}
hide(G, 'Navigator', function Navigator() { illegal(); });
Object.setPrototypeOf(navigator, G.Navigator.prototype);
hide(G, 'navigator', navigator);
hide(G, 'clientInformation', navigator);

/* ------------------------------------------------------------ crypto */

const crypto = {
  getRandomValues(a) {
    if (!ArrayBuffer.isView(a)) throw new TypeError('getRandomValues: not a typed array');
    if (a.byteLength > 65536) throw new DOMException('too many bytes', 'QuotaExceededError');
    new Uint8Array(a.buffer, a.byteOffset, a.byteLength).set(new Uint8Array(X.random(a.byteLength)));
    return a;
  },
  randomUUID() {
    const b = new Uint8Array(X.random(16)); b[6] = (b[6] & 15) | 64; b[8] = (b[8] & 63) | 128;
    const h = [...b].map(x => x.toString(16).padStart(2, '0')).join('');
    return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`;
  },
  subtle: {
    digest(alg, data) { return new Promise((res, rej) => { try { res(X.digest(typeof alg === 'string' ? alg : alg.name, data)); } catch (e) { rej(e); } }); },
    importKey(fmt, key, alg, ext, uses) {
      return new Promise((res, rej) => {
        const name = typeof alg === 'string' ? alg : alg.name;
        if (fmt !== 'raw' || name !== 'HMAC') return rej(new DOMException('only raw HMAC keys', 'NotSupportedError'));
        res({ type: 'secret', extractable: !!ext, algorithm: { name, hash: alg.hash }, usages: uses, _raw: key });
      });
    },
    sign(alg, key, data) { return new Promise((res, rej) => { try { const h = key.algorithm.hash; res(X.hmac(typeof h === 'string' ? h : h.name, key._raw, data)); } catch (e) { rej(e); } }); },
    verify(alg, key, sig, data) { return this.sign(alg, key, data).then(s => { const a = new Uint8Array(s), b = new Uint8Array(sig.buffer || sig); return a.length === b.length && a.every((x, i) => x === b[i]); }); },
  },
};
hide(G, 'crypto', crypto);
hide(G, 'Crypto', function Crypto() { illegal(); });

/* ------------------------------------------------------------ storage */

class Storage {
  constructor(persist) { hide(this, '_d', {}); hide(this, '_p', persist); hide(this, '_t', 0);
    if (persist) { try { const s = X.storageRead(); if (s) this._d = JSON.parse(s) || {}; } catch (e) {} } }
  _save() { if (this._p && !this._t) this._t = setTimeout(() => { this._t = 0; X.storageWrite(JSON.stringify(this._d)); }, 200); }
  get length() { return Object.keys(this._d).length; }
  key(i) { return Object.keys(this._d)[i] ?? null; }
  getItem(k) { k = String(k); return Object.prototype.hasOwnProperty.call(this._d, k) ? this._d[k] : null; }
  setItem(k, v) { this._d[String(k)] = String(v); this._save(); }
  removeItem(k) { delete this._d[String(k)]; this._save(); }
  clear() { this._d = {}; this._save(); }
}
const storageProxy = s => new Proxy(s, {
  get(t, k) { if (typeof k === 'symbol' || k in Storage.prototype || k in t) { const v = Reflect.get(t, k, t); return typeof v === 'function' ? v.bind(t) : v; } return t.getItem(k) ?? undefined; },
  set(t, k, v) { if (typeof k === 'symbol' || k in Storage.prototype) return Reflect.set(t, k, v); t.setItem(k, v); return true; },
  deleteProperty(t, k) { t.removeItem(k); return true; },
  has(t, k) { return k in Storage.prototype || t.getItem(k) !== null; },
  ownKeys(t) { return Object.keys(t._d); },
  getOwnPropertyDescriptor(t, k) { const v = t.getItem(k); return v === null ? undefined : { value: v, enumerable: true, configurable: true, writable: true }; },
});
hide(G, 'Storage', Storage);
hide(G, 'localStorage', storageProxy(new Storage(true)));
hide(G, 'sessionStorage', storageProxy(new Storage(false)));

/* ------------------------------------------------------------ Blob, File, FormData */

const toBytes = v => {
  if (v instanceof Blob) return v._b;
  if (v instanceof ArrayBuffer) return new Uint8Array(v);
  if (ArrayBuffer.isView(v)) return new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
  return new Uint8Array(X.utf8Encode(String(v)));
};
class Blob {
  constructor(parts = [], opts = {}) {
    const chunks = [...parts].map(toBytes);
    const n = chunks.reduce((s, c) => s + c.length, 0);
    const b = new Uint8Array(n);
    let o = 0;
    for (const c of chunks) { b.set(c, o); o += c.length; }
    hide(this, '_b', b);
    this.type = String(opts.type || '').toLowerCase();
  }
  get size() { return this._b.length; }
  slice(a = 0, b = this.size, t = '') { return new Blob([this._b.slice(a, b)], { type: t }); }
  text() { return Promise.resolve(X.utf8Decode(this._b)); }
  arrayBuffer() { return Promise.resolve(this._b.slice().buffer); }
  bytes() { return Promise.resolve(this._b.slice()); }
  stream() { const b = this._b; return { getReader() { let done = false; return { read: () => Promise.resolve(done ? { done: true } : (done = true, { done: false, value: b })), releaseLock() {}, cancel() { return Promise.resolve(); } }; } }; }
}
class File extends Blob { constructor(p, name, o = {}) { super(p, o); this.name = String(name); this.lastModified = o.lastModified || Date.now(); } }
hide(G, 'Blob', Blob);
hide(G, 'File', File);
class FileReader extends EventTarget {
  constructor() { super(); this.readyState = 0; this.result = null; this.error = null; }
  _read(b, f) { this.readyState = 1; setTimeout(() => { b.arrayBuffer().then(ab => { this.result = f(ab, b); this.readyState = 2;
    for (const t of ['load', 'loadend']) dispatch(this, new ProgressEvent(t, { loaded: b.size, total: b.size })); }); }, 0); }
  readAsArrayBuffer(b) { this._read(b, ab => ab); }
  readAsText(b) { this._read(b, ab => X.utf8Decode(ab)); }
  readAsBinaryString(b) { this._read(b, ab => { let s = ''; for (const c of new Uint8Array(ab)) s += String.fromCharCode(c); return s; }); }
  readAsDataURL(b) { this._read(b, (ab, bl) => { let s = ''; for (const c of new Uint8Array(ab)) s += String.fromCharCode(c); return 'data:' + (bl.type || 'application/octet-stream') + ';base64,' + btoa(s); }); }
  abort() { this.readyState = 2; }
}
defineHandlers(FileReader.prototype);
hide(G, 'FileReader', FileReader);
class FormData {
  constructor(form) {
    hide(this, '_l', []);
    if (form && form.elements) for (const e of form.elements) {
      if (!e.name || e.disabled || /^(submit|button|reset|image|file)$/.test(e.type)) continue;
      if (/^(checkbox|radio)$/.test(e.type) && !e.checked) continue;
      this._l.push([e.name, e.value]);
    }
  }
  append(k, v, fn) { this._l.push([String(k), v instanceof Blob ? (fn ? new File([v], fn, v) : v) : String(v)]); }
  set(k, v, fn) { this.delete(k); this.append(k, v, fn); }
  delete(k) { this._l = this._l.filter(p => p[0] !== String(k)); }
  get(k) { const p = this._l.find(p => p[0] === String(k)); return p ? p[1] : null; }
  getAll(k) { return this._l.filter(p => p[0] === String(k)).map(p => p[1]); }
  has(k) { return this._l.some(p => p[0] === String(k)); }
  forEach(f, t) { for (const [k, v] of this._l) f.call(t, v, k, this); }
  entries() { return this._l.map(p => p.slice())[Symbol.iterator](); }
  keys() { return this._l.map(p => p[0])[Symbol.iterator](); }
  values() { return this._l.map(p => p[1])[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
}
hide(G, 'FormData', FormData);

/* body -> [bytes|string|null, content type] */
function encodeBody(body) {
  if (body === undefined || body === null) return [null, null];
  if (typeof body === 'string') return [body, 'text/plain;charset=UTF-8'];
  if (body instanceof URLSearchParams) return [body.toString(), 'application/x-www-form-urlencoded;charset=UTF-8'];
  if (body instanceof FormData) {
    const bnd = '----GlyphexFormBoundary' + crypto.randomUUID().replace(/-/g, '').slice(0, 16);
    const parts = [];
    for (const [k, v] of body._l) {
      if (v instanceof Blob) parts.push(`--${bnd}\r\nContent-Disposition: form-data; name="${k}"; filename="${v.name || 'blob'}"\r\nContent-Type: ${v.type || 'application/octet-stream'}\r\n\r\n`, v, '\r\n');
      else parts.push(`--${bnd}\r\nContent-Disposition: form-data; name="${k}"\r\n\r\n${v}\r\n`);
    }
    parts.push(`--${bnd}--\r\n`);
    return [new Blob(parts)._b, 'multipart/form-data; boundary=' + bnd];
  }
  if (body instanceof Blob) return [body._b, body.type || null];
  if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) return [toBytes(body), null];
  return [String(body), 'text/plain;charset=UTF-8'];
}

/* ------------------------------------------------------------ fetch */

class Headers {
  constructor(init) {
    hide(this, '_m', new Map());
    if (init instanceof Headers) init.forEach((v, k) => this.append(k, v));
    else if (Array.isArray(init)) for (const [k, v] of init) this.append(k, v);
    else if (init && typeof init === 'object') for (const k of Object.keys(init)) this.append(k, init[k]);
  }
  append(k, v) { k = String(k).toLowerCase(); v = String(v).trim(); const o = this._m.get(k); this._m.set(k, o !== undefined ? o + ', ' + v : v); }
  set(k, v) { this._m.set(String(k).toLowerCase(), String(v).trim()); }
  get(k) { return this._m.get(String(k).toLowerCase()) ?? null; }
  getSetCookie() { return []; }
  has(k) { return this._m.has(String(k).toLowerCase()); }
  delete(k) { this._m.delete(String(k).toLowerCase()); }
  forEach(f, t) { for (const [k, v] of [...this._m].sort()) f.call(t, v, k, this); }
  entries() { return [...this._m].sort()[Symbol.iterator](); }
  keys() { return [...this._m.keys()].sort()[Symbol.iterator](); }
  values() { return [...this._m].sort().map(p => p[1])[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
  _lines() { return [...this._m].map(([k, v]) => k + ': ' + v).join('\n'); }
}
hide(G, 'Headers', Headers);
const parseRespHeaders = s => { const h = new Headers(); for (const line of (s || '').split('\n')) { const i = line.indexOf(':'); if (i > 0) h.append(line.slice(0, i), line.slice(i + 1)); } return h; };
const STATUS = { 200: 'OK', 201: 'Created', 204: 'No Content', 206: 'Partial Content', 301: 'Moved Permanently', 302: 'Found',
  303: 'See Other', 304: 'Not Modified', 307: 'Temporary Redirect', 308: 'Permanent Redirect', 400: 'Bad Request',
  401: 'Unauthorized', 403: 'Forbidden', 404: 'Not Found', 405: 'Method Not Allowed', 409: 'Conflict', 410: 'Gone',
  413: 'Payload Too Large', 429: 'Too Many Requests', 500: 'Internal Server Error', 502: 'Bad Gateway',
  503: 'Service Unavailable', 504: 'Gateway Timeout' };
class Body {
  _take() { if (this.bodyUsed) return Promise.reject(new TypeError('body already used')); this.bodyUsed = true; return Promise.resolve(this._bytes || new Uint8Array(0)); }
  arrayBuffer() { return this._take().then(b => b.slice().buffer); }
  bytes() { return this._take().then(b => b.slice()); }
  text() { return this._take().then(b => X.utf8Decode(b)); }
  json() { return this.text().then(t => JSON.parse(t)); }
  blob() { return this._take().then(b => new Blob([b], { type: this.headers.get('content-type') || '' })); }
  formData() { return this.text().then(t => { const f = new FormData(); for (const [k, v] of new URLSearchParams(t)) f.append(k, v); return f; }); }
  get body() { const b = this._bytes; if (!b) return null; let done = false;
    return { locked: false, getReader: () => ({ read: () => Promise.resolve(done ? { done: true, value: undefined } : (done = true, this.bodyUsed = true, { done: false, value: b })), releaseLock() {}, cancel() { return Promise.resolve(); }, closed: Promise.resolve() }), cancel() { return Promise.resolve(); } }; }
}
class Response extends Body {
  constructor(body = null, init = {}) {
    super();
    const [b, ct] = encodeBody(body);
    hide(this, '_bytes', b === null ? null : toBytes(b));
    this.status = init.status ?? 200; this.statusText = init.statusText ?? (STATUS[this.status] || '');
    this.headers = new Headers(init.headers); if (ct && !this.headers.has('content-type')) this.headers.set('content-type', ct);
    this.ok = this.status >= 200 && this.status < 300; this.url = ''; this.redirected = false; this.type = 'default'; this.bodyUsed = false;
  }
  clone() { const r = new Response(null, { status: this.status, statusText: this.statusText, headers: this.headers }); hide(r, '_bytes', this._bytes); r.url = this.url; r.type = this.type; r.redirected = this.redirected; return r; }
  static error() { const r = new Response(null, { status: 0 }); r.type = 'error'; return r; }
  static json(d, i) { return new Response(JSON.stringify(d), Object.assign({ headers: { 'content-type': 'application/json' } }, i)); }
  static redirect(u, s = 302) { return new Response(null, { status: s, headers: { location: u } }); }
}
class Request extends Body {
  constructor(input, init = {}) {
    super();
    const src = input instanceof Request ? input : null;
    this.url = src ? src.url : new URL(String(input), X.location()).href;
    this.method = String(init.method || (src && src.method) || 'GET').toUpperCase();
    this.headers = new Headers(init.headers || (src && src.headers));
    this.credentials = init.credentials || (src && src.credentials) || 'same-origin';
    this.redirect = init.redirect || (src && src.redirect) || 'follow';
    this.mode = init.mode || 'cors'; this.cache = init.cache || 'default'; this.referrer = 'about:client'; this.integrity = '';
    this.signal = init.signal || (src && src.signal) || new AbortController().signal; this.keepalive = !!init.keepalive;
    this.destination = ''; this.referrerPolicy = '';
    hide(this, '_raw', init.body !== undefined ? init.body : (src ? src._raw : null));
    const [b] = encodeBody(this._raw);
    hide(this, '_bytes', b === null ? null : toBytes(b));
    this.bodyUsed = false;
  }
  clone() { return new Request(this); }
}
hide(G, 'Response', Response);
hide(G, 'Request', Request);

class AbortSignal extends EventTarget {
  constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
  throwIfAborted() { if (this.aborted) throw this.reason; }
  static abort(r) { const c = new AbortController(); c.abort(r); return c.signal; }
  static timeout(ms) { const c = new AbortController(); setTimeout(() => c.abort(new DOMException('signal timed out', 'TimeoutError')), ms); return c.signal; }
  static any(list) { const c = new AbortController(); for (const s of list) { if (s.aborted) { c.abort(s.reason); break; } s.addEventListener('abort', () => c.abort(s.reason)); } return c.signal; }
}
class AbortController {
  constructor() { this.signal = new AbortSignal(); }
  abort(reason) {
    const s = this.signal;
    if (s.aborted) return;
    s.aborted = true; s.reason = reason === undefined ? new DOMException('This operation was aborted', 'AbortError') : reason;
    const ev = new Event('abort');
    dispatch(s, ev);
    if (typeof s.onabort === 'function') try { s.onabort(ev); } catch (e) { report(e); }
  }
}
hide(G, 'AbortSignal', AbortSignal);
hide(G, 'AbortController', AbortController);

function blobResponse(url) {
  const b = blobStore.get(url.replace(/#.*$/, ''));
  if (!b) return null;
  const r = new Response(b, { status: 200, headers: { 'content-type': b.type } });
  r.url = url;
  return r;
}
function dataResponse(url) {
  const m = /^data:([^,]*?)(;base64)?,(.*)$/s.exec(url);
  if (!m) return null;
  let bytes;
  if (m[2]) { const s = atob(decodeURIComponent(m[3])); bytes = new Uint8Array(s.length); for (let i = 0; i < s.length; i++) bytes[i] = s.charCodeAt(i); }
  else bytes = new Uint8Array(X.utf8Encode(decodeURIComponent(m[3])));
  const r = new Response(bytes, { status: 200, headers: { 'content-type': m[1] || 'text/plain;charset=US-ASCII' } });
  r.url = url;
  return r;
}
hide(G, 'fetch', function (input, init = {}) {
  let req;
  try { req = new Request(input, init); } catch (e) { return Promise.reject(e); }
  if (req.signal.aborted) return Promise.reject(req.signal.reason);
  if (/^blob:/.test(req.url)) { const r = blobResponse(req.url); return r ? Promise.resolve(r) : Promise.reject(new TypeError('Failed to fetch')); }
  if (/^data:/.test(req.url)) { const r = dataResponse(req.url); return r ? Promise.resolve(r) : Promise.reject(new TypeError('Failed to fetch')); }
  return new Promise((resolve, reject) => {
    const [body, ct] = encodeBody(req._raw);
    if (ct && !req.headers.has('content-type')) req.headers.set('content-type', ct);
    let done = false;
    const id = X.request(req.method, req.url, req.headers._lines(), body, { manual: req.redirect === 'manual', omit: req.credentials === 'omit' },
      (status, url, headers, bytes, err) => {
        if (done) return;
        done = true;
        if (err !== null || !status) return reject(new TypeError('Failed to fetch' + (err ? ' (' + err + ')' : '')));
        const r = new Response(null, { status, headers: parseRespHeaders(headers) });
        hide(r, '_bytes', new Uint8Array(bytes));
        r.url = url; r.redirected = url !== req.url; r.type = new URL(url).origin === location.origin ? 'basic' : 'cors';
        if (req.redirect === 'error' && status >= 300 && status < 400) return reject(new TypeError('Failed to fetch (redirect)'));
        resolve(r);
      });
    req.signal.addEventListener('abort', () => { if (!done) { done = true; X.abort(id); reject(req.signal.reason); } });
  });
});

/* ------------------------------------------------------------ XMLHttpRequest */

class XMLHttpRequestEventTarget extends EventTarget {}
defineHandlers(XMLHttpRequestEventTarget.prototype);
class XMLHttpRequest extends XMLHttpRequestEventTarget {
  constructor() {
    super();
    this.readyState = 0; this.status = 0; this.statusText = ''; this.responseURL = ''; this.responseType = '';
    this.timeout = 0; this.withCredentials = false; this.upload = new XMLHttpRequestEventTarget();
    hide(this, '_h', new Headers()); hide(this, '_rh', null); hide(this, '_bytes', null); hide(this, '_id', 0);
  }
  open(method, url, async = true) {
    hide(this, '_method', String(method).toUpperCase());
    hide(this, '_url', new URL(String(url), X.location()).href);
    hide(this, '_async', async !== false);
    this._h = new Headers(); this._bytes = null; this._rh = null; this.status = 0; this.statusText = '';
    this._state(1);
  }
  _state(s) { this.readyState = s; dispatch(this, new Event('readystatechange')); }
  setRequestHeader(k, v) { if (this.readyState !== 1) throw new DOMException('not opened', 'InvalidStateError'); this._h.append(k, v); }
  overrideMimeType(m) { hide(this, '_mime', m); }
  getResponseHeader(k) { return this._rh ? this._rh.get(k) : null; }
  getAllResponseHeaders() { if (!this._rh) return ''; let s = ''; this._rh.forEach((v, k) => { s += k + ': ' + v + '\r\n'; }); return s; }
  get responseText() { if (this.responseType && this.responseType !== 'text') throw new DOMException('', 'InvalidStateError'); return this._bytes ? X.utf8Decode(this._bytes) : ''; }
  get responseXML() { return null; }
  get response() {
    if (this.readyState !== 4 && this.responseType !== '' && this.responseType !== 'text') return null;
    const b = this._bytes || new Uint8Array(0);
    switch (this.responseType) {
      case 'arraybuffer': return b.slice().buffer;
      case 'blob': return new Blob([b], { type: this._rh && this._rh.get('content-type') || '' });
      case 'json': try { return JSON.parse(X.utf8Decode(b)); } catch (e) { return null; }
      case 'document': return null;
      default: return X.utf8Decode(b);
    }
  }
  send(body = null) {
    if (this.readyState !== 1) throw new DOMException('not opened', 'InvalidStateError');
    const [b, ct] = encodeBody(this._method === 'GET' || this._method === 'HEAD' ? null : body);
    if (ct && !this._h.has('content-type')) this._h.set('content-type', ct);
    const finish = (status, url, headers, bytes, err) => {
      if (this.readyState === 0) return;
      if (err !== null || !status) {
        this.status = 0; this._state(4);
        for (const t of ['error', 'loadend']) dispatch(this, new ProgressEvent(t));
        return;
      }
      this.status = status; this.statusText = STATUS[status] || ''; this.responseURL = url;
      this._rh = parseRespHeaders(headers);
      this._bytes = new Uint8Array(bytes);
      this._state(2); this._state(3);
      dispatch(this, new ProgressEvent('progress', { lengthComputable: true, loaded: this._bytes.length, total: this._bytes.length }));
      this._state(4);
      for (const t of ['load', 'loadend']) dispatch(this, new ProgressEvent(t, { lengthComputable: true, loaded: this._bytes.length, total: this._bytes.length }));
    };
    if (/^data:/.test(this._url) || /^blob:/.test(this._url)) {
      const r = /^data:/.test(this._url) ? dataResponse(this._url) : blobResponse(this._url);
      setTimeout(() => r ? finish(200, this._url, 'content-type: ' + (r.headers.get('content-type') || ''), r._bytes.slice().buffer, null) : finish(0, '', '', null, 'not found'), 0);
      return;
    }
    dispatch(this, new ProgressEvent('loadstart'));
    if (!this._async) {
      const r = X.request(this._method, this._url, this._h._lines(), b, { sync: true }, null);
      finish(r[0], r[1], r[2], r[3], r[4]);
      return;
    }
    this._id = X.request(this._method, this._url, this._h._lines(), b, { omit: false }, finish);
    if (this.timeout > 0) setTimeout(() => { if (this.readyState !== 4 && this.readyState !== 0) { X.abort(this._id); this.readyState = 4; dispatch(this, new ProgressEvent('timeout')); dispatch(this, new ProgressEvent('loadend')); } }, this.timeout);
  }
  abort() { if (this._id) X.abort(this._id); const was = this.readyState; this.readyState = 0; if (was > 0 && was < 4) { dispatch(this, new ProgressEvent('abort')); dispatch(this, new ProgressEvent('loadend')); } }
}
Object.assign(XMLHttpRequest, { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 });
Object.assign(XMLHttpRequest.prototype, { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 });
hide(G, 'XMLHttpRequestEventTarget', XMLHttpRequestEventTarget);
hide(G, 'XMLHttpRequest', XMLHttpRequest);

/* ------------------------------------------------------------ WebSocket */

class WebSocket extends EventTarget {
  constructor(url, protocols) {
    super();
    let u;
    try { u = new URL(String(url), X.location()); } catch (e) { throw new DOMException('invalid URL', 'SyntaxError'); }
    if (u.protocol === 'http:') u.protocol = 'ws:';
    if (u.protocol === 'https:') u.protocol = 'wss:';
    if (u.protocol !== 'ws:' && u.protocol !== 'wss:') throw new DOMException('URL scheme must be ws or wss', 'SyntaxError');
    this.url = u.href; this.readyState = 0; this.protocol = ''; this.extensions = ''; this.bufferedAmount = 0; this.binaryType = 'blob';
    const list = protocols === undefined ? [] : Array.isArray(protocols) ? protocols : [protocols];
    hide(this, '_id', X.wsOpen(u.href, list.join(', '), (kind, data, code, reason) => {
      if (kind === 'open') { this.readyState = 1; this.protocol = list[0] || ''; dispatch(this, new Event('open')); }
      else if (kind === 'message') {
        let d = data;
        if (typeof d !== 'string' && this.binaryType === 'blob') d = new Blob([d]);
        dispatch(this, new MessageEvent('message', { data: d, origin: u.origin }));
      } else if (kind === 'error') dispatch(this, new Event('error'));
      else if (kind === 'close') { this.readyState = 3; dispatch(this, new CloseEvent('close', { code, reason, wasClean: code === 1000 })); }
    }));
  }
  send(data) {
    if (this.readyState === 0) throw new DOMException('still connecting', 'InvalidStateError');
    if (this.readyState !== 1) return;
    if (data instanceof Blob) data = data._b;
    X.wsSend(this._id, data);
  }
  close(code, reason) { if (this.readyState >= 2) return; this.readyState = 2; X.wsClose(this._id, code, reason); }
}
Object.assign(WebSocket, { CONNECTING: 0, OPEN: 1, CLOSING: 2, CLOSED: 3 });
Object.assign(WebSocket.prototype, { CONNECTING: 0, OPEN: 1, CLOSING: 2, CLOSED: 3 });
defineHandlers(WebSocket.prototype);
hide(G, 'WebSocket', WebSocket);

/* ------------------------------------------------------------ observers */

const mutationObservers = new Set();
class MutationObserver {
  constructor(cb) { hide(this, '_cb', cb); hide(this, '_targets', []); hide(this, '_queued', false); }
  observe(target, opts) { if (!this._targets.includes(target)) this._targets.push(target); mutationObservers.add(this); }
  disconnect() { this._targets = []; mutationObservers.delete(this); }
  takeRecords() { return []; }
}
hide(G, '__flushMutations', function () {
  for (const mo of [...mutationObservers]) {
    const recs = mo._targets.map(t => ({ type: 'childList', target: t, addedNodes: [], removedNodes: [], previousSibling: null,
      nextSibling: null, attributeName: null, attributeNamespace: null, oldValue: null }));
    try { mo._cb.call(mo, recs, mo); } catch (e) { report(e); }
  }
});
hide(G, 'MutationObserver', MutationObserver);
hide(G, 'WebKitMutationObserver', MutationObserver);
class IntersectionObserver {
  constructor(cb, opts = {}) { hide(this, '_cb', cb); this.root = opts.root || null; this.rootMargin = opts.rootMargin || '0px'; this.thresholds = [].concat(opts.threshold || 0); }
  observe(t) { setTimeout(() => { const r = rectOf(t); try { this._cb([{ target: t, isIntersecting: true, intersectionRatio: 1, boundingClientRect: r,
    intersectionRect: r, rootBounds: new DOMRect(0, 0, innerWidth, innerHeight), time: X.perfNow() }], this); } catch (e) { report(e); } }, 0); }
  unobserve() {} disconnect() {} takeRecords() { return []; }
}
hide(G, 'IntersectionObserver', IntersectionObserver);
hide(G, 'IntersectionObserverEntry', function IntersectionObserverEntry() {});
class ResizeObserver {
  constructor(cb) { hide(this, '_cb', cb); }
  observe(t) { setTimeout(() => { const r = rectOf(t); try { this._cb([{ target: t, contentRect: r, borderBoxSize: [{ inlineSize: r.width, blockSize: r.height }],
    contentBoxSize: [{ inlineSize: r.width, blockSize: r.height }] }], this); } catch (e) { report(e); } }, 0); }
  unobserve() {} disconnect() {}
}
hide(G, 'ResizeObserver', ResizeObserver);
hide(G, 'BroadcastChannel', class BroadcastChannel extends EventTarget { constructor(n) { super(); this.name = n; } postMessage() {} close() {} });
hide(G, 'MessageChannel', class MessageChannel { constructor() { const mk = () => { const p = new EventTarget(); p.postMessage = d => setTimeout(() => dispatch(p._other, new MessageEvent('message', { data: d })), 0); p.start = noop; p.close = noop; defineHandlers(p); return p; };
  this.port1 = mk(); this.port2 = mk(); this.port1._other = this.port2; this.port2._other = this.port1;
  for (const p of [this.port1, this.port2]) p.addEventListener('message', e => { if (typeof p.onmessage === 'function') {} }); } });
hide(G, 'Notification', class Notification extends EventTarget { constructor() { super(); throw new TypeError('Notifications are not available'); }
  static requestPermission() { return Promise.resolve('denied'); } static get permission() { return 'denied'; } });
hide(G, 'CSS', { supports(a, b) { const s = b === undefined ? String(a) : a + ':' + b; return !/^\s*(selector|font-tech|font-format)\(/.test(s); },
  escape(s) { return String(s).replace(/([^\w-])/g, '\\$1').replace(/^(\d)/, '\\3$1 '); }, px: v => v + 'px', number: v => v });
hide(G, 'CSSStyleSheet', class CSSStyleSheet { constructor() { this.cssRules = []; } replaceSync() {} replace() { return Promise.resolve(this); } insertRule() { return 0; } deleteRule() {} });
hide(G, 'customElements', (() => { const reg = new Map(); return { define(n, c) { reg.set(n, c); }, get: n => reg.get(n), whenDefined: n => Promise.resolve(reg.get(n)), upgrade() {} }; })());
hide(G, 'trustedTypes', undefined);
hide(G, 'speechSynthesis', undefined);
hide(G, 'caches', undefined);
hide(G, 'indexedDB', undefined);
hide(G, 'Worker', undefined);
hide(G, 'SharedWorker', undefined);

/* Intl: QuickJS has none; enough for feature checks and simple formatting */
if (typeof G.Intl === 'undefined') {
  const tzo = () => X.tzOffset(Date.now());
  const tzName = () => { const o = -tzo(); return o === 0 ? 'UTC' : 'Etc/GMT' + (o > 0 ? '-' : '+') + Math.abs(o / 60); };
  class DateTimeFormat { constructor(loc, o) { this._o = o || {}; } format(d) { return new Date(d ?? Date.now()).toLocaleString(); }
    formatToParts(d) { return [{ type: 'literal', value: this.format(d) }]; }
    resolvedOptions() { return { locale: 'en-US', calendar: 'gregory', numberingSystem: 'latn', timeZone: this._o.timeZone || tzName(), hour12: false }; }
    static supportedLocalesOf() { return ['en-US']; } }
  class NumberFormat { constructor(l, o) { this._o = o || {}; } format(n) { const d = this._o.maximumFractionDigits;
    return d !== undefined ? Number(n).toFixed(d) : String(n); } formatToParts(n) { return [{ type: 'integer', value: this.format(n) }]; }
    resolvedOptions() { return Object.assign({ locale: 'en-US', numberingSystem: 'latn' }, this._o); } static supportedLocalesOf() { return ['en-US']; } }
  class Collator { compare(a, b) { a = String(a); b = String(b); return a < b ? -1 : a > b ? 1 : 0; } resolvedOptions() { return { locale: 'en-US' }; } }
  class PluralRules { select(n) { return n === 1 ? 'one' : 'other'; } resolvedOptions() { return { locale: 'en-US' }; } }
  class RelativeTimeFormat { format(v, u) { return v + ' ' + u + (Math.abs(v) === 1 ? '' : 's'); } }
  class ListFormat { format(l) { return [...l].join(', '); } }
  class Segmenter { segment(s) { return [...String(s)].map((c, i) => ({ segment: c, index: i, input: s })); } }
  hide(G, 'Intl', { DateTimeFormat, NumberFormat, Collator, PluralRules, RelativeTimeFormat, ListFormat, Segmenter,
    getCanonicalLocales: l => [].concat(l || []), supportedValuesOf: () => [] });
}

/* error reporting to the page (window.onerror / unhandledrejection would need engine hooks) */
hide(G, 'onerror', null);

/* globals the classes need */
for (const [k, v] of Object.entries({ Event, UIEvent, MouseEvent, PointerEvent, KeyboardEvent, FocusEvent, InputEvent, CustomEvent,
  MessageEvent, ProgressEvent, CloseEvent, ErrorEvent, HashChangeEvent, PopStateEvent, SubmitEvent, StorageEvent,
  PageTransitionEvent, AnimationEvent, TransitionEvent, TouchEvent, WheelEvent, PromiseRejectionEvent,
  SecurityPolicyViolationEvent, Node, Element, HTMLElement, Document })) hide(G, k, v);

/* ------------------------------------------------------------ site compatibility

   DDoS-Guard (e.g. Anna's Archive searches) sometimes asks for a CAPTCHA: a
   checkbox and a picture of letters inside an iframe, which this engine does
   not run. Show the same CAPTCHA in the page itself: the picture comes from
   the site's own /.well-known/ddos-guard/ddgc and the typed answer goes to
   its /ddgcr, exactly what its iframe would do. The person reading solves
   it; nothing is guessed or skipped. */
G.addEventListener('load', () => setTimeout(() => {
  const box = document.getElementById('ddg-captcha');
  if (!box || box.__gx || !/ddos-guard|DDoS-Guard/i.test(document.documentElement.innerHTML.slice(0, 4000) + document.title)) return;
  box.__gx = true;
  const el = (tag, css, text) => { const e = document.createElement(tag); if (css) e.setAttribute('style', css); if (text) e.textContent = text; return e; };
  const wrap = el('div', 'border:2px solid #000;border-radius:12px;padding:16px;margin:16px 0;max-width:520px;background:#fff;color:#000');
  wrap.appendChild(el('p', 'font-weight:bold;margin:0 0 8px', 'Prove you are a person'));
  const note = el('p', 'margin:0 0 12px', 'This site checks visitors with a picture of letters. Show it, then type what you see.');
  wrap.appendChild(note);
  const img = el('img', 'display:none;width:270px;height:120px;border:1px solid #000;margin:0 0 12px');
  wrap.appendChild(img);
  const form = el('form', 'display:none;margin:0');
  const input = el('input');
  input.setAttribute('type', 'text'); input.setAttribute('name', 'captcha'); input.setAttribute('autocomplete', 'off');
  input.setAttribute('placeholder', 'The letters in the picture');
  form.appendChild(input);
  const btn = 'border:2px solid #000;border-radius:8px;padding:8px 16px;background:#fff;font-weight:bold';
  const send = el('button', btn + ';margin-left:8px', 'Send'); send.setAttribute('type', 'submit');
  form.appendChild(send);
  wrap.appendChild(form);
  const show = el('button', btn + ';margin-top:4px', 'Show the picture'); show.setAttribute('type', 'button');
  wrap.appendChild(show);
  const msg = el('p', 'margin:8px 0 0');
  wrap.appendChild(msg);
  box.parentNode.insertBefore(wrap, box);
  let hash = null;
  const load = reason => {
    msg.textContent = 'Loading the picture…';
    fetch('/.well-known/ddos-guard/ddgc' + (reason ? '?reason=' + reason : ''), { method: 'GET', credentials: 'include' })
      .then(r => r.json()).then(d => {
        hash = d && d.response_hash;
        const im = d && d.image;
        if (!hash || !im) { msg.textContent = 'The site sent no picture. Try again in a moment.'; return; }
        img.setAttribute('src', /^data:/.test(im) ? im : 'data:image/png;base64,' + im);
        img.style.display = 'block'; form.style.display = 'block'; show.textContent = 'Another picture';
        msg.textContent = '';
      }).catch(e => { msg.textContent = 'Could not load the picture (' + e + ').'; });
  };
  show.addEventListener('click', e => { e.preventDefault(); load(hash ? 'refresh' : ''); });
  form.addEventListener('submit', e => {
    e.preventDefault();
    const v = (input.value || '').trim();
    if (!hash || !v) { msg.textContent = 'Type the letters from the picture first.'; return; }
    msg.textContent = 'Checking…';
    fetch('/.well-known/ddos-guard/ddgcr?hash=' + String(hash).toUpperCase() + '&response=' + encodeURIComponent(v.toLowerCase()),
          { method: 'GET', credentials: 'include' }).then(r => {
      if (r.status === 200) { msg.textContent = 'Thank you. Opening the page…'; setTimeout(() => location.reload(), 600); }
      else { msg.textContent = 'That did not match. Here is a new picture.'; input.value = ''; load('wrong'); }
    }).catch(e => { msg.textContent = 'Could not send the answer (' + e + ').'; });
  });
}, 400));

/* document.body's on* attributes are window handlers */
const body = document.body;
if (body) for (const n of ['load', 'unload', 'beforeunload', 'hashchange', 'popstate', 'message', 'online', 'offline', 'pageshow', 'pagehide', 'resize', 'storage']) {
  const code = body.getAttribute('on' + n);
  if (code) { try { G.__bodyHandlers[n] = new Function('event', code); } catch (e) { report(e); } }
}
})();
