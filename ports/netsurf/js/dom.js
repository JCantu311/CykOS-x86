/*
 * CykOS: a fuller DOM for NetSurf's JavaScript.
 *
 * NetSurf's bindings implement a core of the DOM in C; the rest of the
 * interfaces exist only as stubs that return undefined. This file, run in
 * every page before its own scripts (appended to polyfill.js), implements
 * much of the rest in JavaScript on top of that core:
 *
 *  - Element: tagName, children, querySelector(All), matches, closest,
 *    getElementsByClassName, remove/append/prepend/before/after/
 *    replaceWith, insertAdjacentHTML/Element/Text, outerHTML, innerText,
 *    toggleAttribute, getAttributeNames, dataset, hidden, style (a
 *    CSSStyleDeclaration over the style attribute), click(), focus(),
 *    blur(), geometry (zero: scripts cannot see the layout);
 *  - Document: querySelector(All), getElementsByClassName/Name, title,
 *    readyState, forms/images/links/scripts, defaultView, ...;
 *  - Event, CustomEvent, MouseEvent, KeyboardEvent... constructors,
 *    document.createEvent(interface) with the init*Event() methods, and
 *    addEventListener options ({capture, once, passive, signal});
 *  - MutationObserver (on the DOM's mutation events);
 *  - fetch(), XMLHttpRequest, Headers, Request, Response, FormData, Blob
 *    (through NetSurf's cache; see "networking" below);
 *  - window: requestAnimationFrame, queueMicrotask, performance,
 *    getComputedStyle, matchMedia, localStorage/sessionStorage (kept for
 *    the page's lifetime only), atob/btoa, TextEncoder/TextDecoder, URL,
 *    URLSearchParams, structuredClone, screen, history, scroll functions;
 *  - new Image(), new Option(), new Audio(); a 2D canvas context that keeps
 *    its state but draws nothing; createElementNS() in the XHTML namespace.
 *
 * Selector matching supports type, #id, .class, [attr] with = ~= |= ^= $=
 * *= (and the i flag), the combinators " ", >, + and ~, and the
 * pseudo-classes :first-child, :last-child, :only-child, :nth-child(),
 * :nth-last-child(), :first-of-type, :last-of-type, :only-of-type,
 * :nth-of-type(), :nth-last-of-type(), :not(), :is(), :where(), :has(),
 * :root, :empty, :checked, :disabled, :enabled, :link, :any-link, :scope.
 */
(function (G) {
"use strict";

var hasOwn = Object.prototype.hasOwnProperty;

/* Define (replacing NetSurf's stubs) a method, getter or accessor. */
function method(proto, name, fn) {
	if (!proto) return;
	Object.defineProperty(proto, name, { value: fn, writable: true, configurable: true, enumerable: false });
}
function accessor(proto, name, get, set) {
	if (!proto) return;
	var d = { get: get, configurable: true, enumerable: true };
	if (set) d.set = set;
	Object.defineProperty(proto, name, d);
}
function value(obj, name, v) {
	Object.defineProperty(obj, name, { value: v, writable: true, configurable: true, enumerable: false });
}

var NodeP = G.Node && Node.prototype;
var ElementP = G.Element && Element.prototype;
var HTMLElementP = G.HTMLElement && HTMLElement.prototype;
var DocumentP = G.Document && Document.prototype;
var CharacterDataP = G.CharacterData && CharacterData.prototype;
var DocumentFragmentP = G.DocumentFragment && DocumentFragment.prototype;

function isElement(n) { return n != null && n.nodeType === 1; }

/* ---- collections ---------------------------------------------------- */

/* NetSurf's NodeList: array-style access, iteration */
if (G.NodeList) {
	var NLP = NodeList.prototype;
	method(NLP, "forEach", function (fn, self) {
		for (var i = 0, n = this.length; i < n; i++) fn.call(self, this.item(i), i, this);
	});
	method(NLP, Symbol.iterator, function* () {
		for (var i = 0, n = this.length; i < n; i++) yield this.item(i);
	});
	method(NLP, "entries", function* () { for (var i = 0; i < this.length; i++) yield [i, this.item(i)]; });
	method(NLP, "keys", function* () { for (var i = 0; i < this.length; i++) yield i; });
	method(NLP, "values", function* () { for (var i = 0; i < this.length; i++) yield this.item(i); });
}

/* A static collection (an Array with item() and namedItem()). */
function collection(list) {
	value(list, "item", function (i) { return this[i] === undefined ? null : this[i]; });
	value(list, "namedItem", function (name) {
		for (var i = 0; i < this.length; i++) {
			var e = this[i];
			if (e.id === name || e.getAttribute("name") === name) return e;
		}
		return null;
	});
	return list;
}

function firstElement(n) {
	return n.nodeType === 9 ? n.documentElement : n.firstElementChild;
}

/* Calls fn on every element below root, in document order; stops when fn
 * returns true. */
function eachDescendant(root, fn) {
	for (var c = firstElement(root); c != null; c = c.nextElementSibling) {
		if (fn(c) === true) return true;
		if (eachDescendant(c, fn)) return true;
	}
	return false;
}

/* ---- selectors ------------------------------------------------------ */

var selectorCache = new Map();

function SyntaxErr(msg) {
	var e = new SyntaxError(msg);
	e.name = "SyntaxError";
	return e;
}

function parseSelectorList(text) {
	var cached = selectorCache.get(text);
	if (cached) return cached;
	var pos = 0, src = String(text);

	function ws() { while (pos < src.length && /\s/.test(src[pos])) pos++; }
	function ident() {
		var m = /^(?:-?(?:[A-Za-z_ -￿]|\\.)(?:[\w -￿-]|\\.)*|--[\w-]*)/.exec(src.slice(pos));
		if (!m) throw SyntaxErr("bad selector: " + src);
		pos += m[0].length;
		return m[0].replace(/\\(.)/g, "$1");
	}
	function str() {
		var q = src[pos++], out = "";
		while (pos < src.length && src[pos] !== q) {
			if (src[pos] === "\\") pos++;
			out += src[pos++];
		}
		pos++;
		return out;
	}
	function parenText() {
		var depth = 1, start = pos;
		while (pos < src.length && depth > 0) {
			var ch = src[pos];
			if (ch === "(") depth++;
			else if (ch === ")") depth--;
			else if (ch === '"' || ch === "'") { str(); continue; }
			pos++;
		}
		return src.slice(start, pos - 1);
	}
	function compound() {
		var c = { tag: null, ids: [], classes: [], attrs: [], pseudos: [] };
		var any = false;
		if (src[pos] === "*") { pos++; any = true; }
		else if (/[A-Za-z_\\-]/.test(src[pos] || "")) { c.tag = ident().toUpperCase(); any = true; }
		for (;;) {
			var ch = src[pos];
			if (ch === "#") { pos++; c.ids.push(ident()); }
			else if (ch === ".") { pos++; c.classes.push(ident()); }
			else if (ch === "[") {
				pos++; ws();
				var a = { name: ident().toLowerCase(), op: null, value: null, icase: false };
				ws();
				var m = /^([~|^$*]?=)/.exec(src.slice(pos));
				if (m) {
					a.op = m[1]; pos += m[1].length; ws();
					a.value = (src[pos] === '"' || src[pos] === "'") ? str() : ident();
					ws();
					if (/[iIsS]/.test(src[pos] || "") && /\s*\]/.test(src.slice(pos + 1))) {
						a.icase = src[pos].toLowerCase() === "i"; pos++; ws();
					}
				}
				if (src[pos] !== "]") throw SyntaxErr("bad selector: " + src);
				pos++;
				c.attrs.push(a);
			} else if (ch === ":") {
				pos++;
				if (src[pos] === ":") pos++;  /* pseudo-elements never match */
				var p = { name: ident().toLowerCase(), arg: null };
				if (src[pos] === "(") { pos++; p.arg = parenText(); }
				c.pseudos.push(p);
			} else break;
			any = true;
		}
		if (!any) throw SyntaxErr("bad selector: " + src);
		return c;
	}
	function complex() {
		/* list of [combinator, compound], combinator of the first is null */
		var parts = [];
		ws();
		parts.push([null, compound()]);
		for (;;) {
			var save = pos;
			ws();
			var ch = src[pos];
			if (pos >= src.length || ch === "," || ch === ")") { pos = save; break; }
			var comb = " ";
			if (ch === ">" || ch === "+" || ch === "~") { comb = ch; pos++; ws(); }
			else if (save === pos) throw SyntaxErr("bad selector: " + src);
			parts.push([comb, compound()]);
		}
		return parts;
	}
	var list = [];
	for (;;) {
		list.push(complex());
		ws();
		if (src[pos] === ",") { pos++; continue; }
		if (pos < src.length) throw SyntaxErr("bad selector: " + src);
		break;
	}
	for (var i = 0; i < list.length; i++) {
		/* precompile pseudo-class arguments */
		list[i].forEach(function (part) {
			part[1].pseudos.forEach(function (p) {
				if (/^(not|is|where|matches|has)$/.test(p.name)) p.list = parseSelectorList(p.name === "has" ? p.arg.replace(/^\s*([>+~])/, ":scope $1") : p.arg);
				else if (/^nth-/.test(p.name)) p.nth = parseNth(p.arg);
			});
		});
	}
	if (selectorCache.size > 200) selectorCache.clear();
	selectorCache.set(text, list);
	return list;
}

function parseNth(arg) {
	var s = String(arg).trim().toLowerCase().replace(/\s+of\s+.*$/, "");
	if (s === "odd") return [2, 1];
	if (s === "even") return [2, 0];
	var m = /^([+-]?\d*)n\s*(?:([+-])\s*(\d+))?$/.exec(s);
	if (m) {
		var a = m[1] === "" || m[1] === "+" ? 1 : m[1] === "-" ? -1 : parseInt(m[1], 10);
		var b = m[2] ? parseInt(m[3], 10) * (m[2] === "-" ? -1 : 1) : 0;
		return [a, b];
	}
	if (/^[+-]?\d+$/.test(s)) return [0, parseInt(s, 10)];
	throw SyntaxErr("bad :nth argument: " + arg);
}

function nthMatch(nth, index) {   /* index counts from 1 */
	var a = nth[0], b = nth[1];
	if (a === 0) return index === b;
	var n = (index - b) / a;
	return n >= 0 && Math.floor(n) === n;
}

function elementIndex(el, ofType, fromEnd) {
	var i = 1, tag = el.nodeName;
	for (var s = fromEnd ? el.nextElementSibling : el.previousElementSibling; s;
	     s = fromEnd ? s.nextElementSibling : s.previousElementSibling)
		if (!ofType || s.nodeName === tag) i++;
	return i;
}

function hasClass(el, name) {
	var cls = el.getAttribute("class");
	if (!cls) return false;
	return (" " + cls.replace(/\s+/g, " ") + " ").indexOf(" " + name + " ") >= 0;
}

function attrMatch(el, a) {
	if (!el.hasAttribute(a.name)) return false;
	if (a.op === null) return true;
	var v = el.getAttribute(a.name) || "", want = a.value;
	if (a.icase) { v = v.toLowerCase(); want = want.toLowerCase(); }
	switch (a.op) {
	case "=": return v === want;
	case "~=": return want !== "" && v.split(/\s+/).indexOf(want) >= 0;
	case "|=": return v === want || v.indexOf(want + "-") === 0;
	case "^=": return want !== "" && v.indexOf(want) === 0;
	case "$=": return want !== "" && v.slice(-want.length) === want;
	case "*=": return want !== "" && v.indexOf(want) >= 0;
	}
	return false;
}

function pseudoMatch(el, p, scope) {
	switch (p.name) {
	case "first-child": return el.previousElementSibling == null;
	case "last-child": return el.nextElementSibling == null;
	case "only-child": return el.previousElementSibling == null && el.nextElementSibling == null;
	case "first-of-type": return elementIndex(el, true, false) === 1;
	case "last-of-type": return elementIndex(el, true, true) === 1;
	case "only-of-type": return elementIndex(el, true, false) === 1 && elementIndex(el, true, true) === 1;
	case "nth-child": return nthMatch(p.nth, elementIndex(el, false, false));
	case "nth-last-child": return nthMatch(p.nth, elementIndex(el, false, true));
	case "nth-of-type": return nthMatch(p.nth, elementIndex(el, true, false));
	case "nth-last-of-type": return nthMatch(p.nth, elementIndex(el, true, true));
	case "not": return !listMatch(el, p.list, scope);
	case "is": case "where": case "matches": return listMatch(el, p.list, scope);
	case "has": return eachDescendant(el, function (d) { return listMatch(d, p.list, el); });
	case "root": return el.parentNode != null && el.parentNode.nodeType === 9;
	case "scope": return scope ? el === scope : (el.parentNode != null && el.parentNode.nodeType === 9);
	case "empty":
		for (var c = el.firstChild; c; c = c.nextSibling)
			if (c.nodeType === 1 || (c.nodeType === 3 && c.nodeValue !== "")) return false;
		return true;
	case "checked": return el.checked === true || (el.nodeName === "OPTION" && el.selected === true);
	case "disabled": return el.disabled === true;
	case "enabled": return /^(INPUT|BUTTON|SELECT|TEXTAREA|OPTION|FIELDSET)$/.test(el.nodeName) && el.disabled !== true;
	case "link": case "any-link": return /^(A|AREA|LINK)$/.test(el.nodeName) && el.hasAttribute("href");
	case "defined": return true;
	default: return false;   /* :hover, :focus, :visited, ... */
	}
}

function compoundMatch(el, c, scope) {
	if (c.tag !== null && el.nodeName !== c.tag) return false;
	for (var i = 0; i < c.ids.length; i++) if (el.getAttribute("id") !== c.ids[i]) return false;
	for (i = 0; i < c.classes.length; i++) if (!hasClass(el, c.classes[i])) return false;
	for (i = 0; i < c.attrs.length; i++) if (!attrMatch(el, c.attrs[i])) return false;
	for (i = 0; i < c.pseudos.length; i++) if (!pseudoMatch(el, c.pseudos[i], scope)) return false;
	return true;
}

/* Does el match parts[0..k] with parts[k] matching el itself? */
function complexMatch(el, parts, k, scope) {
	if (!compoundMatch(el, parts[k][1], scope)) return false;
	if (k === 0) return true;
	var comb = parts[k][0];
	if (comb === ">") {
		var p = el.parentNode;
		return isElement(p) && complexMatch(p, parts, k - 1, scope);
	}
	if (comb === " ") {
		for (p = el.parentNode; isElement(p); p = p.parentNode)
			if (complexMatch(p, parts, k - 1, scope)) return true;
		return false;
	}
	if (comb === "+") {
		var s = el.previousElementSibling;
		return s != null && complexMatch(s, parts, k - 1, scope);
	}
	for (s = el.previousElementSibling; s != null; s = s.previousElementSibling)  /* ~ */
		if (complexMatch(s, parts, k - 1, scope)) return true;
	return false;
}

function listMatch(el, list, scope) {
	for (var i = 0; i < list.length; i++)
		if (complexMatch(el, list[i], list[i].length - 1, scope)) return true;
	return false;
}

function query(root, sel, all) {
	var list = parseSelectorList(sel);
	var scope = root.nodeType === 1 ? root : null;
	/* fast path: a lone #id in a document */
	if (root.nodeType === 9 && list.length === 1 && list[0].length === 1) {
		var c = list[0][0][1];
		if (c.ids.length === 1 && c.tag === null && !c.classes.length && !c.attrs.length && !c.pseudos.length) {
			var e = root.getElementById(c.ids[0]);
			return all ? collection(e ? [e] : []) : e;
		}
	}
	var out = [];
	eachDescendant(root, function (el) {
		if (listMatch(el, list, scope)) {
			out.push(el);
			if (!all) return true;
		}
	});
	return all ? collection(out) : (out[0] || null);
}

function byClassName(root, names) {
	var want = String(names).trim().split(/\s+/).filter(Boolean);
	var out = [];
	if (want.length) eachDescendant(root, function (el) {
		for (var i = 0; i < want.length; i++) if (!hasClass(el, want[i])) return;
		out.push(el);
	});
	return collection(out);
}

/* ---- node manipulation ------------------------------------------------ */

function ownerDoc(n) { return n.nodeType === 9 ? n : n.ownerDocument; }

/* The nodes (and strings, as text) as one node. */
function toNode(doc, nodes) {
	if (nodes.length === 1) return typeof nodes[0] === "object" && nodes[0] !== null ? nodes[0] : doc.createTextNode(String(nodes[0]));
	var f = doc.createDocumentFragment();
	for (var i = 0; i < nodes.length; i++)
		f.appendChild(typeof nodes[i] === "object" && nodes[i] !== null ? nodes[i] : doc.createTextNode(String(nodes[i])));
	return f;
}

/* Parses HTML into a fragment, using a scratch element's innerHTML. */
function fragmentFrom(doc, html, context) {
	var tag = context && /^(TBODY|THEAD|TFOOT|TR|TABLE|SELECT|UL|OL)$/.test(context.nodeName) ? context.nodeName.toLowerCase() : "div";
	var holder = doc.createElement(tag);
	holder.innerHTML = html;
	var f = doc.createDocumentFragment();
	while (holder.firstChild) f.appendChild(holder.firstChild);
	return f;
}

var childNodeMixin = {
	remove: function () { if (this.parentNode) this.parentNode.removeChild(this); },
	before: function () { var p = this.parentNode; if (p && arguments.length) p.insertBefore(toNode(ownerDoc(this), arguments), this); },
	after: function () { var p = this.parentNode; if (p && arguments.length) p.insertBefore(toNode(ownerDoc(this), arguments), this.nextSibling); },
	replaceWith: function () {
		var p = this.parentNode;
		if (!p) return;
		if (arguments.length) p.replaceChild(toNode(ownerDoc(this), arguments), this);
		else p.removeChild(this);
	}
};
var parentNodeMixin = {
	append: function () { if (arguments.length) this.appendChild(toNode(ownerDoc(this), arguments)); },
	prepend: function () { if (arguments.length) this.insertBefore(toNode(ownerDoc(this), arguments), this.firstChild); },
	replaceChildren: function () {
		while (this.firstChild) this.removeChild(this.firstChild);
		if (arguments.length) this.appendChild(toNode(ownerDoc(this), arguments));
	},
	querySelector: function (s) { return query(this, s, false); },
	querySelectorAll: function (s) { return query(this, s, true); },
	getElementsByClassName: function (n) { return byClassName(this, n); }
};
[ElementP, CharacterDataP].forEach(function (p) {
	for (var k in childNodeMixin) method(p, k, childNodeMixin[k]);
});
[ElementP, DocumentP, DocumentFragmentP].forEach(function (p) {
	for (var k in parentNodeMixin) method(p, k, parentNodeMixin[k]);
	accessor(p, "children", function () {
		var a = [];
		for (var c = firstElement(this); c; c = c.nextElementSibling) a.push(c);
		return collection(a);
	});
	accessor(p, "childElementCount", function () {
		var n = 0;
		for (var c = firstElement(this); c; c = c.nextElementSibling) n++;
		return n;
	});
});
[DocumentP, DocumentFragmentP].forEach(function (p) {
	accessor(p, "firstElementChild", function () {
		if (this.nodeType === 9) return this.documentElement;
		for (var c = this.firstChild; c; c = c.nextSibling) if (c.nodeType === 1) return c;
		return null;
	});
	accessor(p, "lastElementChild", function () {
		if (this.nodeType === 9) return this.documentElement;
		for (var c = this.lastChild; c; c = c.previousSibling) if (c.nodeType === 1) return c;
		return null;
	});
});
if (DocumentFragmentP) method(DocumentFragmentP, "getElementById", function (id) {
	return query(this, "#" + CSSescape(id), false);
});

if (NodeP) {
	accessor(NodeP, "isConnected", function () {
		for (var n = this; n; n = n.parentNode) if (n.nodeType === 9) return true;
		return false;
	});
	method(NodeP, "getRootNode", function () {
		var n = this;
		while (n.parentNode) n = n.parentNode;
		return n;
	});
	method(NodeP, "isSameNode", function (o) { return this === o; });
}

/* ---- Element ---------------------------------------------------------- */

if (ElementP) {
	accessor(ElementP, "tagName", function () { return this.nodeName; });
	accessor(ElementP, "localName", function () { return this.nodeName.toLowerCase(); });
	method(ElementP, "matches", function (s) { return listMatch(this, parseSelectorList(s), null); });
	method(ElementP, "webkitMatchesSelector", ElementP.matches);
	method(ElementP, "closest", function (s) {
		var list = parseSelectorList(s);
		for (var e = this; isElement(e); e = e.parentNode)
			if (listMatch(e, list, null)) return e;
		return null;
	});
	method(ElementP, "toggleAttribute", function (name, force) {
		var has = this.hasAttribute(name);
		if (force === undefined) force = !has;
		if (force && !has) this.setAttribute(name, "");
		if (!force && has) this.removeAttribute(name);
		return force;
	});
	method(ElementP, "getAttributeNames", function () {
		var a = this.attributes, out = [];
		for (var i = 0; i < a.length; i++) out.push(a.item(i).name);
		return out;
	});
	method(ElementP, "hasAttributes", function () { return this.attributes.length > 0; });
	method(ElementP, "insertAdjacentElement", function (where, el) {
		switch (String(where).toLowerCase()) {
		case "beforebegin": if (!this.parentNode) return null; this.parentNode.insertBefore(el, this); break;
		case "afterbegin": this.insertBefore(el, this.firstChild); break;
		case "beforeend": this.appendChild(el); break;
		case "afterend": if (!this.parentNode) return null; this.parentNode.insertBefore(el, this.nextSibling); break;
		default: throw new SyntaxError("bad position: " + where);
		}
		return el;
	});
	method(ElementP, "insertAdjacentHTML", function (where, html) {
		var w = String(where).toLowerCase();
		var ctx = (w === "beforebegin" || w === "afterend") ? this.parentNode : this;
		this.insertAdjacentElement(w, fragmentFrom(this.ownerDocument, html, ctx));
	});
	method(ElementP, "insertAdjacentText", function (where, text) {
		this.insertAdjacentElement(where, this.ownerDocument.createTextNode(String(text)));
	});
	accessor(ElementP, "outerHTML", function () {
		var d = this.ownerDocument.createElement("div");
		d.appendChild(this.cloneNode(true));
		return d.innerHTML;
	}, function (html) {
		var p = this.parentNode;
		if (!p) return;
		p.replaceChild(fragmentFrom(this.ownerDocument, html, p), this);
	});
	/* No layout information reaches scripts: geometry is zero. */
	var rect = function () {
		return { x: 0, y: 0, top: 0, left: 0, right: 0, bottom: 0, width: 0, height: 0, toJSON: function () { return this; } };
	};
	method(ElementP, "getBoundingClientRect", rect);
	method(ElementP, "getClientRects", function () { return []; });
	["clientWidth", "clientHeight", "clientTop", "clientLeft", "scrollWidth", "scrollHeight"].forEach(function (k) {
		accessor(ElementP, k, function () { return 0; });
	});
	["scrollTop", "scrollLeft"].forEach(function (k) {
		accessor(ElementP, k, function () { return 0; }, function () {});
	});
	method(ElementP, "scrollIntoView", function () {});
	method(ElementP, "scrollTo", function () {});
	method(ElementP, "scrollBy", function () {});
	method(ElementP, "setPointerCapture", function () {});
	method(ElementP, "releasePointerCapture", function () {});
	method(ElementP, "animate", function () {
		return { finished: Promise.resolve(), cancel: function () {}, play: function () {}, pause: function () {}, addEventListener: function () {} };
	});
	method(ElementP, "attachShadow", function () {
		throw new (G.DOMException || Error)("Shadow DOM is not supported", "NotSupportedError");
	});
}

if (CharacterDataP) {
	accessor(CharacterDataP, "data", function () { return this.nodeValue; }, function (v) { this.nodeValue = String(v); });
	accessor(CharacterDataP, "length", function () { return this.nodeValue.length; });
	method(CharacterDataP, "appendData", function (s) { this.nodeValue += s; });
	method(CharacterDataP, "substringData", function (o, n) { return this.nodeValue.substr(o, n); });
	method(CharacterDataP, "insertData", function (o, s) { var v = this.nodeValue; this.nodeValue = v.slice(0, o) + s + v.slice(o); });
	method(CharacterDataP, "deleteData", function (o, n) { var v = this.nodeValue; this.nodeValue = v.slice(0, o) + v.slice(o + n); });
	method(CharacterDataP, "replaceData", function (o, n, s) { var v = this.nodeValue; this.nodeValue = v.slice(0, o) + s + v.slice(o + n); });
	accessor(CharacterDataP, "nextElementSibling", function () {
		for (var n = this.nextSibling; n; n = n.nextSibling) if (n.nodeType === 1) return n;
		return null;
	});
	accessor(CharacterDataP, "previousElementSibling", function () {
		for (var n = this.previousSibling; n; n = n.previousSibling) if (n.nodeType === 1) return n;
		return null;
	});
}
if (G.Text) accessor(Text.prototype, "wholeText", function () { return this.nodeValue; });

/* ---- HTMLElement ------------------------------------------------------ */

function kebab(prop) {
	if (prop === "cssFloat") return "float";
	if (prop.indexOf("-") >= 0) return prop.toLowerCase();
	return prop.replace(/^(webkit|moz|ms|o)(?=[A-Z])/, "-$1").replace(/[A-Z]/g, function (m) { return "-" + m.toLowerCase(); });
}
function camel(prop) {
	return prop.replace(/-([a-z])/g, function (m, c) { return c.toUpperCase(); });
}

/* "a: b; c: d" -> Map */
function parseDeclarations(text) {
	var m = new Map(), depth = 0, quote = null, start = 0;
	text = String(text);
	function take(end) {
		var d = text.slice(start, end), i = d.indexOf(":");
		if (i > 0) {
			var k = d.slice(0, i).trim().toLowerCase(), v = d.slice(i + 1).trim();
			if (k && v) m.set(k, v);
		}
	}
	for (var i = 0; i < text.length; i++) {
		var ch = text[i];
		if (quote) { if (ch === quote) quote = null; else if (ch === "\\") i++; }
		else if (ch === '"' || ch === "'") quote = ch;
		else if (ch === "(") depth++;
		else if (ch === ")") depth--;
		else if (ch === ";" && depth <= 0) { take(i); start = i + 1; }
	}
	take(text.length);
	return m;
}
function serialiseDeclarations(m) {
	var out = [];
	m.forEach(function (v, k) { out.push(k + ": " + v); });
	return out.join("; ");
}

/* A CSSStyleDeclaration over an element's style attribute. */
function styleOf(el, readonly) {
	function read() { return parseDeclarations(el.getAttribute("style") || ""); }
	function write(m) {
		if (readonly) return;
		var s = serialiseDeclarations(m);
		if (s) el.setAttribute("style", s); else if (el.hasAttribute("style")) el.removeAttribute("style");
	}
	var api = {
		getPropertyValue: function (p) {
			var v = read().get(kebab(String(p)));
			return v === undefined ? "" : v.replace(/\s*!important$/i, "");
		},
		getPropertyPriority: function (p) {
			return /!important$/i.test(read().get(kebab(String(p))) || "") ? "important" : "";
		},
		setProperty: function (p, v, prio) {
			var m = read(), k = kebab(String(p));
			if (v === null || v === undefined || String(v) === "") m.delete(k);
			else m.set(k, String(v) + (prio === "important" ? " !important" : ""));
			write(m);
		},
		removeProperty: function (p) {
			var m = read(), k = kebab(String(p)), old = m.get(k) || "";
			m.delete(k);
			write(m);
			return old;
		},
		item: function (i) { return Array.from(read().keys())[i] || ""; },
		get length() { return read().size; },
		get cssText() { return serialiseDeclarations(read()); },
		set cssText(v) { write(parseDeclarations(v)); },
		get parentRule() { return null; }
	};
	return new Proxy(api, {
		get: function (t, k) {
			if (typeof k !== "string" || k in t) return Reflect.get(t, k);
			if (/^\d+$/.test(k)) return t.item(+k);
			return t.getPropertyValue(k);
		},
		set: function (t, k, v) {
			if (typeof k !== "string") return false;
			if (k === "cssText") t.cssText = v;
			else t.setProperty(k, v);
			return true;
		},
		has: function (t, k) { return typeof k === "string"; }
	});
}

if (HTMLElementP) {
	accessor(HTMLElementP, "style", function () { return styleOf(this, false); },
		 function (v) { this.setAttribute("style", String(v)); });
	accessor(HTMLElementP, "hidden", function () { return this.hasAttribute("hidden"); },
		 function (v) { this.toggleAttribute("hidden", !!v); });
	accessor(HTMLElementP, "innerText", function () { return this.textContent; },
		 function (v) { this.textContent = v == null ? "" : String(v); });
	accessor(HTMLElementP, "outerText", function () { return this.textContent; });
	accessor(HTMLElementP, "dataset", function () {
		var el = this;
		function attr(k) { return "data-" + kebab(String(k)); }
		return new Proxy({}, {
			get: function (t, k) {
				if (typeof k !== "string") return undefined;
				var v = el.getAttribute(attr(k));
				return v === null ? undefined : v;
			},
			set: function (t, k, v) { el.setAttribute(attr(k), String(v)); return true; },
			deleteProperty: function (t, k) { el.removeAttribute(attr(k)); return true; },
			has: function (t, k) { return el.hasAttribute(attr(k)); },
			ownKeys: function () {
				return el.getAttributeNames().filter(function (n) { return n.indexOf("data-") === 0; })
					.map(function (n) { return camel(n.slice(5)); });
			},
			getOwnPropertyDescriptor: function (t, k) {
				var v = el.getAttribute(attr(k));
				return v === null ? undefined : { value: v, writable: true, enumerable: true, configurable: true };
			}
		});
	});
	accessor(HTMLElementP, "tabIndex", function () {
		var v = parseInt(this.getAttribute("tabindex"), 10);
		return isNaN(v) ? (/^(A|BUTTON|INPUT|SELECT|TEXTAREA)$/.test(this.nodeName) ? 0 : -1) : v;
	}, function (v) { this.setAttribute("tabindex", String(v)); });
	accessor(HTMLElementP, "accessKey", function () { return this.getAttribute("accesskey") || ""; },
		 function (v) { this.setAttribute("accesskey", String(v)); });
	accessor(HTMLElementP, "draggable", function () { return this.getAttribute("draggable") === "true"; },
		 function (v) { this.setAttribute("draggable", v ? "true" : "false"); });
	accessor(HTMLElementP, "contentEditable", function () { return this.getAttribute("contenteditable") || "inherit"; },
		 function (v) { this.setAttribute("contenteditable", String(v)); });
	accessor(HTMLElementP, "isContentEditable", function () { return false; });
	accessor(HTMLElementP, "translate", function () { return this.getAttribute("translate") !== "no"; },
		 function (v) { this.setAttribute("translate", v ? "yes" : "no"); });
	accessor(HTMLElementP, "spellcheck", function () { return this.getAttribute("spellcheck") === "true"; },
		 function (v) { this.setAttribute("spellcheck", v ? "true" : "false"); });
	["offsetWidth", "offsetHeight", "offsetTop", "offsetLeft"].forEach(function (k) {
		accessor(HTMLElementP, k, function () { return 0; });
	});
	accessor(HTMLElementP, "offsetParent", function () { return this.ownerDocument.body; });
	method(HTMLElementP, "click", function () {
		if (this.disabled === true) return;
		var e = new MouseEvent("click", { bubbles: true, cancelable: true });
		this.dispatchEvent(e);
	});
	method(HTMLElementP, "focus", function () { focused = this; });
	method(HTMLElementP, "blur", function () { if (focused === this) focused = null; });
}
var focused = null;

/* The document's base URL (NetSurf's baseURI does not give it). */
function docURL() {
	var b = document.querySelector("base[href]");
	if (b) try { return new URL(b.getAttribute("href"), location.href).href; } catch (e) {}
	return location.href;
}

/* URL-valued reflected attributes, resolved against the document. */
function reflectURL(ctor, prop, attr) {
	if (!G[ctor]) return;
	accessor(G[ctor].prototype, prop, function () {
		var v = this.getAttribute(attr);
		if (v === null) return "";
		try { return new URL(v, docURL()).href; } catch (e) { return v; }
	}, function (v) { this.setAttribute(attr, String(v)); });
}
function reflect(ctor, prop, attr, kind) {
	if (!G[ctor]) return;
	attr = attr || prop.toLowerCase();
	if (kind === "bool")
		accessor(G[ctor].prototype, prop, function () { return this.hasAttribute(attr); },
			 function (v) { this.toggleAttribute(attr, !!v); });
	else
		accessor(G[ctor].prototype, prop, function () { var v = this.getAttribute(attr); return v === null ? "" : v; },
			 function (v) { this.setAttribute(attr, String(v)); });
}
reflectURL("HTMLAnchorElement", "href", "href");
reflectURL("HTMLAreaElement", "href", "href");
reflectURL("HTMLFormElement", "action", "action");
reflectURL("HTMLIFrameElement", "src", "src");
reflectURL("HTMLSourceElement", "src", "src");
reflectURL("HTMLMediaElement", "src", "src");
reflectURL("HTMLLinkElement", "href", "href");
reflectURL("HTMLScriptElement", "src", "src");
reflectURL("HTMLImageElement", "src", "src");
reflectURL("HTMLEmbedElement", "src", "src");
reflectURL("HTMLInputElement", "src", "src");
/* <base href> resolves against the document's own URL. */
if (G.HTMLBaseElement) accessor(HTMLBaseElement.prototype, "href", function () {
	var v = this.getAttribute("href");
	if (v === null) return location.href;
	try { return new URL(v, location.href).href; } catch (e) { return v; }
}, function (v) { this.setAttribute("href", String(v)); });
reflect("HTMLAnchorElement", "download");
reflect("HTMLAnchorElement", "type");
reflect("HTMLAnchorElement", "ping");
reflect("HTMLImageElement", "srcset");
reflect("HTMLImageElement", "sizes");
reflect("HTMLImageElement", "loading");
reflect("HTMLImageElement", "decoding");
reflect("HTMLImageElement", "crossOrigin", "crossorigin");
reflect("HTMLInputElement", "placeholder");
reflect("HTMLInputElement", "required", null, "bool");
reflect("HTMLInputElement", "autofocus", null, "bool");
reflect("HTMLInputElement", "multiple", null, "bool");
reflect("HTMLInputElement", "pattern");
reflect("HTMLInputElement", "min");
reflect("HTMLInputElement", "max");
reflect("HTMLInputElement", "step");
reflect("HTMLInputElement", "autocomplete");
reflect("HTMLTextAreaElement", "placeholder");
reflect("HTMLTextAreaElement", "required", null, "bool");
reflect("HTMLSelectElement", "required", null, "bool");
reflect("HTMLButtonElement", "type");
reflect("HTMLFormElement", "name");
reflect("HTMLFormElement", "noValidate", "novalidate", "bool");
reflect("HTMLScriptElement", "async", null, "bool");
reflect("HTMLLinkElement", "as");
reflect("HTMLLinkElement", "crossOrigin", "crossorigin");
reflect("HTMLDetailsElement", "open", null, "bool");
reflect("HTMLDialogElement", "open", null, "bool");
reflect("HTMLLabelElement", "htmlFor", "for");

if (G.HTMLAnchorElement) {
	var AP = HTMLAnchorElement.prototype;
	["protocol", "host", "hostname", "port", "pathname", "search", "hash", "origin", "username", "password"].forEach(function (k) {
		accessor(AP, k, function () {
			try { return new URL(this.href)[k]; } catch (e) { return ""; }
		}, k === "origin" ? undefined : function (v) {
			try { var u = new URL(this.href); u[k] = v; this.href = u.href; } catch (e) {}
		});
	});
	accessor(AP, "text", function () { return this.textContent; }, function (v) { this.textContent = v; });
	accessor(AP, "relList", function () { return (this.getAttribute("rel") || "").split(/\s+/).filter(Boolean); });
}
if (G.HTMLImageElement) {
	var IP = HTMLImageElement.prototype;
	accessor(IP, "complete", function () { return true; });
	accessor(IP, "naturalWidth", function () { return parseInt(this.getAttribute("width"), 10) || 0; });
	accessor(IP, "naturalHeight", function () { return parseInt(this.getAttribute("height"), 10) || 0; });
	accessor(IP, "currentSrc", function () { return this.src; });
	method(IP, "decode", function () { return Promise.resolve(); });
}
/* new Image(), new Option(), new Audio(): elements of this document. */
function elementCtor(name, tag, init) {
	var proto = G[name] && G[name].prototype;
	if (!proto) return;
	var ctor = function () {
		var el = document.createElement(tag);
		if (init) init.apply(el, arguments);
		return el;
	};
	ctor.prototype = proto;
	value(G, { HTMLImageElement: "Image", HTMLOptionElement: "Option", HTMLAudioElement: "Audio" }[name], ctor);
}
elementCtor("HTMLImageElement", "img", function (w, h) {
	if (w !== undefined) this.setAttribute("width", String(w));
	if (h !== undefined) this.setAttribute("height", String(h));
});
elementCtor("HTMLOptionElement", "option", function (text, val, defSel, sel) {
	if (text !== undefined) this.textContent = String(text);
	if (val !== undefined) this.setAttribute("value", String(val));
	if (defSel) this.setAttribute("selected", "");
	if (sel) this.selected = true;
});
elementCtor("HTMLAudioElement", "audio", function (src) {
	if (src !== undefined) this.setAttribute("src", String(src));
});
/* Canvas: only the 2D context's pixel access is native. Drawing does
 * nothing (pages cannot see the result anyway); state is kept so scripts
 * that read it back work. */
if (G.HTMLCanvasElement) {
	var CanP = HTMLCanvasElement.prototype, nativeGetContext = CanP.getContext;
	method(CanP, "getContext", function (type) {
		if (String(type) !== "2d" || !nativeGetContext) return null;
		var c = nativeGetContext.apply(this, arguments);
		return c === undefined ? null : c;
	});
	method(CanP, "toDataURL", function () { return "data:,"; });
	method(CanP, "toBlob", function (cb) { var self = this; setTimeout(function () { cb(null); }, 0); });
	method(CanP, "captureStream", function () { return null; });
}
if (G.CanvasRenderingContext2D) {
	/* NetSurf implements canvas, width, height and the ImageData methods;
	 * its other members are stubs that return undefined. */
	var C2P = CanvasRenderingContext2D.prototype;
	var c2State = { fillStyle: "#000000", strokeStyle: "#000000", lineWidth: 1, lineCap: "butt",
		lineJoin: "miter", miterLimit: 10, lineDashOffset: 0, font: "10px sans-serif", textAlign: "start",
		textBaseline: "alphabetic", direction: "ltr", globalAlpha: 1, globalCompositeOperation: "source-over",
		imageSmoothingEnabled: true, imageSmoothingQuality: "low", shadowBlur: 0, shadowColor: "rgba(0, 0, 0, 0)",
		shadowOffsetX: 0, shadowOffsetY: 0, filter: "none" };
	var c2Key = Symbol("state");
	var c2Get = function (ctx) {
		if (!hasOwn.call(ctx, c2Key)) value(ctx, c2Key, { cur: Object.assign({}, c2State), stack: [] });
		return ctx[c2Key];
	};
	Object.keys(c2State).forEach(function (k) {
		accessor(C2P, k, function () { return c2Get(this).cur[k]; }, function (v) { c2Get(this).cur[k] = v; });
	});
	var nop = function () {};
	["fillRect", "clearRect", "strokeRect", "beginPath", "closePath", "moveTo", "lineTo", "arc", "arcTo",
	 "ellipse", "rect", "roundRect", "quadraticCurveTo", "bezierCurveTo", "fill", "stroke", "clip",
	 "translate", "scale", "rotate", "transform", "setTransform", "resetTransform", "drawImage",
	 "fillText", "strokeText", "drawFocusIfNeeded", "scrollPathIntoView", "reset"].forEach(function (k) {
		method(C2P, k, nop);
	});
	var lineDash = Symbol("dash");
	method(C2P, "setLineDash", function (d) { value(this, lineDash, Array.from(d || [])); });
	method(C2P, "getLineDash", function () { return (this[lineDash] || []).slice(); });
	method(C2P, "save", function () { var s = c2Get(this); s.stack.push(Object.assign({}, s.cur)); });
	method(C2P, "restore", function () { var s = c2Get(this); if (s.stack.length) s.cur = s.stack.pop(); });
	method(C2P, "isPointInPath", function () { return false; });
	method(C2P, "isPointInStroke", function () { return false; });
	method(C2P, "measureText", function (t) {
		var m = /(\d+(?:\.\d+)?)px/.exec(String(this.font || "")), size = m ? parseFloat(m[1]) : 10;
		var w = String(t).length * size * 0.5;
		return { width: w, actualBoundingBoxLeft: 0, actualBoundingBoxRight: w,
			actualBoundingBoxAscent: size * 0.8, actualBoundingBoxDescent: size * 0.2,
			fontBoundingBoxAscent: size * 0.8, fontBoundingBoxDescent: size * 0.2 };
	});
	var gradient = function () { return { addColorStop: nop }; };
	["createLinearGradient", "createRadialGradient", "createConicGradient"].forEach(function (k) {
		method(C2P, k, gradient);
	});
	method(C2P, "createPattern", function () { return { setTransform: nop }; });
	method(C2P, "getTransform", function () {
		return { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0, is2D: true, isIdentity: true };
	});
	method(C2P, "getContextAttributes", function () {
		return { alpha: true, desynchronized: false, colorSpace: "srgb", willReadFrequently: false };
	});
}
if (G.HTMLFormElement) {
	var FP = HTMLFormElement.prototype;
	accessor(FP, "elements", function () {
		return collection(Array.from(this.querySelectorAll("input,select,textarea,button,fieldset,output,object")));
	});
	accessor(FP, "length", function () { return this.elements.length; });
	method(FP, "checkValidity", function () { return true; });
	method(FP, "reportValidity", function () { return true; });
	method(FP, "requestSubmit", function () { this.submit && this.submit(); });
}
["HTMLInputElement", "HTMLSelectElement", "HTMLTextAreaElement", "HTMLButtonElement", "HTMLOutputElement", "HTMLFieldSetElement"].forEach(function (c) {
	if (!G[c]) return;
	var P = G[c].prototype;
	accessor(P, "form", function () { return this.closest("form"); });
	accessor(P, "labels", function () {
		var id = this.id, out = [];
		if (id) out = Array.from(this.ownerDocument.querySelectorAll('label[for="' + CSSescape(id) + '"]'));
		var l = this.closest("label");
		if (l && out.indexOf(l) < 0) out.push(l);
		return collection(out);
	});
	accessor(P, "validity", function () {
		var miss = this.hasAttribute("required") && !this.value;
		return { valid: !miss, valueMissing: miss, typeMismatch: false, patternMismatch: false, tooLong: false,
			 tooShort: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: false };
	});
	accessor(P, "willValidate", function () { return true; });
	accessor(P, "validationMessage", function () { return ""; });
	method(P, "checkValidity", function () { return this.validity.valid; });
	method(P, "reportValidity", function () { return this.validity.valid; });
	method(P, "setCustomValidity", function () {});
});
if (G.HTMLSelectElement) {
	var SP = HTMLSelectElement.prototype;
	accessor(SP, "options", function () { return collection(Array.from(this.querySelectorAll("option"))); });
	accessor(SP, "length", function () { return this.options.length; });
	accessor(SP, "selectedIndex", function () {
		var o = this.options;
		for (var i = 0; i < o.length; i++) if (o[i].selected) return i;
		return o.length && !this.multiple ? 0 : -1;
	}, function (i) {
		var o = this.options;
		for (var j = 0; j < o.length; j++) o[j].selected = (j === i);
	});
	accessor(SP, "selectedOptions", function () {
		return collection(this.options.filter(function (o) { return o.selected; }));
	});
	method(SP, "item", function (i) { return this.options[i] || null; });
	method(SP, "namedItem", function (n) { return this.options.namedItem(n); });
	method(SP, "add", function (opt, before) {
		if (typeof before === "number") before = this.options[before];
		this.insertBefore(opt, before || null);
	});
	method(SP, "remove", function (i) {
		if (arguments.length === 0) { childNodeMixin.remove.call(this); return; }
		var o = this.options[i];
		if (o) o.remove();
	});
}
if (G.HTMLOptionElement) {
	accessor(HTMLOptionElement.prototype, "index", function () {
		var s = this.closest("select");
		return s ? s.options.indexOf(this) : 0;
	});
}
if (G.HTMLTextAreaElement) {
	accessor(HTMLTextAreaElement.prototype, "textLength", function () { return this.value.length; });
}
/* <template>.content: a copy of its children. NetSurf may make templates
 * plain HTMLElements, so it is also on HTMLElement for TEMPLATE only
 * (interfaces with their own content, like <meta>, override it). */
function templateContent() {
	if (this.tagName !== "TEMPLATE") return undefined;
	var f = this.ownerDocument.createDocumentFragment();
	for (var c = this.firstChild; c; c = c.nextSibling) f.appendChild(c.cloneNode(true));
	return f;
}
if (G.HTMLTemplateElement) accessor(HTMLTemplateElement.prototype, "content", templateContent);
if (HTMLElementP && !hasOwn.call(HTMLElementP, "content")) accessor(HTMLElementP, "content", templateContent);

/* ---- Document --------------------------------------------------------- */

var readyState = "loading";
if (DocumentP) {
	accessor(DocumentP, "title", function () {
		var t = this.querySelector("title");
		return t ? t.textContent.replace(/\s+/g, " ").trim() : "";
	}, function (v) {
		var t = this.querySelector("title");
		if (!t) {
			t = this.createElement("title");
			if (this.head) this.head.appendChild(t);
		}
		t.textContent = String(v);
	});
	accessor(DocumentP, "readyState", function () { return readyState; });
	accessor(DocumentP, "defaultView", function () { return G; });
	accessor(DocumentP, "activeElement", function () { return focused && focused.isConnected ? focused : this.body; });
	method(DocumentP, "hasFocus", function () { return true; });
	accessor(DocumentP, "URL", function () { return location.href; });
	accessor(DocumentP, "documentURI", function () { return location.href; });
	accessor(DocumentP, "referrer", function () { return ""; });
	accessor(DocumentP, "domain", function () { return new URL(location.href).hostname; });
	accessor(DocumentP, "origin", function () { return new URL(location.href).origin; });
	accessor(DocumentP, "characterSet", function () { return "UTF-8"; });
	accessor(DocumentP, "charset", function () { return "UTF-8"; });
	accessor(DocumentP, "inputEncoding", function () { return "UTF-8"; });
	accessor(DocumentP, "contentType", function () { return "text/html"; });
	accessor(DocumentP, "compatMode", function () { return "CSS1Compat"; });
	accessor(DocumentP, "visibilityState", function () { return "visible"; });
	accessor(DocumentP, "hidden", function () { return false; });
	accessor(DocumentP, "currentScript", function () { return null; });
	accessor(DocumentP, "scrollingElement", function () { return this.documentElement; });
	accessor(DocumentP, "doctype", function () { return null; });
	accessor(DocumentP, "lastModified", function () { return new Date().toLocaleString(); });
	["forms", "images", "scripts", "embeds", "plugins"].forEach(function (k) {
		var tag = { forms: "form", images: "img", scripts: "script", embeds: "embed", plugins: "embed" }[k];
		accessor(DocumentP, k, function () { return collection(Array.from(this.getElementsByTagName(tag))); });
	});
	accessor(DocumentP, "links", function () { return this.querySelectorAll("a[href],area[href]"); });
	accessor(DocumentP, "anchors", function () { return this.querySelectorAll("a[name]"); });
	accessor(DocumentP, "all", function () { return this.querySelectorAll("*"); });
	method(DocumentP, "getElementsByName", function (n) { return this.querySelectorAll('[name="' + CSSescape(n) + '"]'); });
	method(DocumentP, "createComment", function () { return this.createTextNode(""); });
	method(DocumentP, "importNode", function (n, deep) { return n.cloneNode(!!deep); });
	method(DocumentP, "adoptNode", function (n) { if (n.parentNode) n.parentNode.removeChild(n); return n; });
	method(DocumentP, "elementFromPoint", function () { return null; });
	method(DocumentP, "execCommand", function () { return false; });
	method(DocumentP, "queryCommandSupported", function () { return false; });
	method(DocumentP, "open", function () { return this; });
	method(DocumentP, "close", function () {});
	/* NetSurf gives elements made in the XHTML namespace no HTML
	 * interface (a canvas without getContext): in an HTML document they
	 * are the same as createElement's. */
	var nativeCreateNS = DocumentP.createElementNS;
	method(DocumentP, "createElementNS", function (ns, qname) {
		if (ns === "http://www.w3.org/1999/xhtml") {
			var name = String(qname), colon = name.indexOf(":");
			return this.createElement(colon >= 0 ? name.slice(colon + 1) : name);
		}
		return nativeCreateNS.apply(this, arguments);
	});
}
document.addEventListener("DOMContentLoaded", function () { if (readyState === "loading") readyState = "interactive"; }, true);
G.addEventListener("load", function () { readyState = "complete"; }, true);

/* ---- events ----------------------------------------------------------- */

function makeEvent(type, init, extra) {
	init = init || {};
	var e = document.createEvent("Event");
	e.initEvent(String(type), !!init.bubbles, !!init.cancelable);
	var props = Object.assign({ composed: !!init.composed, timeStamp: performanceNow() }, extra);
	for (var k in props) {
		var v = k in init ? init[k] : props[k];
		Object.defineProperty(e, k, { value: v, configurable: true, enumerable: true });
	}
	return e;
}
var eventExtras = {};
function eventCtor(name, extra) {
	eventExtras[name] = extra;
	var proto = G[name] && G[name].prototype;
	var C = function (type, init) {
		if (!new.target) throw new TypeError("Failed to construct '" + name + "': use new");
		var e = makeEvent(type, init, extra);
		if (proto) Object.setPrototypeOf(e, proto);
		return e;
	};
	if (proto) {
		C.prototype = proto;
		value(proto, "constructor", C);
	}
	value(G, name, C);
}
var uiExtra = { detail: 0, view: null, which: 0 };
var mouseExtra = Object.assign({}, uiExtra, { screenX: 0, screenY: 0, clientX: 0, clientY: 0, pageX: 0, pageY: 0,
	offsetX: 0, offsetY: 0, movementX: 0, movementY: 0, button: 0, buttons: 0, relatedTarget: null,
	ctrlKey: false, shiftKey: false, altKey: false, metaKey: false });
eventCtor("Event", {});
eventCtor("CustomEvent", { detail: null });
eventCtor("UIEvent", uiExtra);
eventCtor("MouseEvent", mouseExtra);
eventCtor("PointerEvent", Object.assign({}, mouseExtra, { pointerId: 1, pointerType: "mouse", isPrimary: true, width: 1, height: 1, pressure: 0 }));
eventCtor("WheelEvent", Object.assign({}, mouseExtra, { deltaX: 0, deltaY: 0, deltaZ: 0, deltaMode: 0 }));
eventCtor("FocusEvent", Object.assign({}, uiExtra, { relatedTarget: null }));
eventCtor("InputEvent", Object.assign({}, uiExtra, { data: null, inputType: "", isComposing: false }));
eventCtor("KeyboardEvent", Object.assign({}, uiExtra, { key: "", code: "", location: 0, repeat: false, isComposing: false,
	ctrlKey: false, shiftKey: false, altKey: false, metaKey: false, keyCode: 0, charCode: 0 }));
eventCtor("ErrorEvent", { message: "", filename: "", lineno: 0, colno: 0, error: null });
eventCtor("HashChangeEvent", { oldURL: "", newURL: "" });
eventCtor("PopStateEvent", { state: null });
eventCtor("MessageEvent", { data: null, origin: "", lastEventId: "", source: null, ports: [] });
eventCtor("ProgressEvent", { lengthComputable: false, loaded: 0, total: 0 });
eventCtor("StorageEvent", { key: null, oldValue: null, newValue: null, url: "", storageArea: null });
/* document.createEvent(interface) and the legacy init*Event() methods;
 * NetSurf's createEvent makes a plain Event whatever is asked for. */
if (DocumentP && DocumentP.createEvent) {
	var nativeCreateEvent = DocumentP.createEvent;
	var legacyEvents = { events: "Event", htmlevents: "Event", svgevents: "Event", uievents: "UIEvent",
		mouseevents: "MouseEvent", keyboardevents: "KeyboardEvent", messageevent: "MessageEvent" };
	method(DocumentP, "createEvent", function (iface) {
		var key = String(iface).toLowerCase(), name = legacyEvents[key];
		if (!name) for (var n in eventExtras) if (n.toLowerCase() === key) name = n;
		if (!name) {
			var err = new Error("The provided event type ('" + iface + "') is invalid.");
			err.name = "NotSupportedError";
			throw err;
		}
		var e = nativeCreateEvent.call(this, "Event");
		var extra = eventExtras[name];
		for (var k in extra) Object.defineProperty(e, k, { value: extra[k], writable: true, configurable: true, enumerable: true });
		if (G[name] && G[name].prototype && name !== "Event") Object.setPrototypeOf(e, G[name].prototype);
		return e;
	});
}
function legacyInit(names) {
	return function (type, bubbles, cancelable) {
		this.initEvent(String(type), !!bubbles, !!cancelable);
		for (var i = 0; i < names.length; i++) {
			var v = arguments[i + 3];
			if (v !== undefined) Object.defineProperty(this, names[i], { value: v, writable: true, configurable: true, enumerable: true });
		}
	};
}
if (G.Event) {
	var mouseInitNames = ["view", "detail", "screenX", "screenY", "clientX", "clientY", "ctrlKey", "altKey", "shiftKey", "metaKey", "button", "relatedTarget"];
	[["CustomEvent", "initCustomEvent", ["detail"]],
	 ["UIEvent", "initUIEvent", ["view", "detail"]],
	 ["MouseEvent", "initMouseEvent", mouseInitNames],
	 ["KeyboardEvent", "initKeyboardEvent", ["view", "key", "location", "ctrlKey", "altKey", "shiftKey", "metaKey"]],
	 ["MessageEvent", "initMessageEvent", ["data", "origin", "lastEventId", "source", "ports"]]].forEach(function (d) {
		var P = G[d[0]] && G[d[0]].prototype;
		method(P && P !== Event.prototype ? P : Event.prototype, d[1], legacyInit(d[2]));
	});
}
if (G.Event) {
	["NONE", "CAPTURING_PHASE", "AT_TARGET", "BUBBLING_PHASE"].forEach(function (k, i) { value(Event, k, i); });
	method(Event.prototype, "composedPath", function () {
		var p = [];
		for (var n = this.target; n; n = n.parentNode) p.push(n);
		if (p.length) p.push(G);
		return p;
	});
	accessor(Event.prototype, "returnValue", function () { return !this.defaultPrevented; },
		 function (v) { if (!v) this.preventDefault(); });
	accessor(Event.prototype, "srcElement", function () { return this.target; });
	accessor(Event.prototype, "cancelBubble", function () { return false; },
		 function (v) { if (v) this.stopPropagation(); });
}

/* An EventTarget for plain objects (and `new EventTarget()`). */
function SimpleTarget() { value(this, "__listeners", {}); }
SimpleTarget.prototype.addEventListener = function (type, fn, opts) {
	if (!fn) return;
	var l = this.__listeners[type] || (this.__listeners[type] = []);
	for (var i = 0; i < l.length; i++) if (l[i].fn === fn) return;
	l.push({ fn: fn, once: !!(opts && opts.once) });
};
SimpleTarget.prototype.removeEventListener = function (type, fn) {
	var l = this.__listeners[type];
	if (l) this.__listeners[type] = l.filter(function (e) { return e.fn !== fn; });
};
SimpleTarget.prototype.dispatchEvent = function (ev) {
	var self = this, l = (this.__listeners[ev.type] || []).slice();
	try { Object.defineProperty(ev, "target", { value: this, configurable: true }); } catch (e) {}
	try { Object.defineProperty(ev, "currentTarget", { value: this, configurable: true }); } catch (e) {}
	l.forEach(function (e) {
		if (e.once) self.removeEventListener(ev.type, e.fn);
		try {
			if (typeof e.fn === "function") e.fn.call(self, ev); else e.fn.handleEvent(ev);
		} catch (err) { reportError(err); }
	});
	var h = this["on" + ev.type];
	if (typeof h === "function") try { h.call(this, ev); } catch (err) { reportError(err); }
	return !ev.defaultPrevented;
};
function reportError(err) { try { console.error(err); } catch (e) {} }
/* Logged errors show their stack, as in other browsers. */
if (G.console) ["log", "info", "warn", "error", "debug", "trace"].forEach(function (k) {
	var orig = console[k];
	if (typeof orig !== "function") return;
	value(console, k, function () {
		var args = Array.prototype.map.call(arguments, function (a) {
			return a instanceof Error && a.stack ? String(a) + "\n" + a.stack : a;
		});
		return orig.apply(console, args);
	});
});
value(G, "reportError", reportError);
if (G.EventTarget) {
	var NativeET = G.EventTarget;
	/* NetSurf takes only a boolean third argument: accept an options
	 * object ({capture, once, passive, signal}) as well. */
	var NETP = NativeET.prototype, nativeAdd = NETP.addEventListener, nativeRemove = NETP.removeEventListener;
	var onceWrappers = new WeakMap();
	method(NETP, "addEventListener", function (type, fn, opts) {
		if (fn == null) return;
		var capture = opts !== null && typeof opts === "object" ? !!opts.capture : !!opts;
		if (opts !== null && typeof opts === "object") {
			var signal = opts.signal, self = this, listener = fn;
			if (signal && signal.aborted) return;
			if (opts.once) {
				var orig = fn, fired = false;
				/* NetSurf may still call a listener removed while its
				 * event is being dispatched: the flag keeps it to once. */
				listener = function (ev) {
					if (fired) return;
					fired = true;
					nativeRemove.call(self, type, listener, capture);
					return typeof orig === "function" ? orig.call(this, ev) : orig.handleEvent(ev);
				};
				var byType = onceWrappers.get(orig);
				if (!byType) onceWrappers.set(orig, byType = {});
				byType[type + (capture ? "/c" : "/b")] = listener;
			}
			if (signal && typeof signal.addEventListener === "function")
				signal.addEventListener("abort", function () { nativeRemove.call(self, type, listener, capture); });
			fn = listener;
		}
		return nativeAdd.call(this, type, fn, capture);
	});
	method(NETP, "removeEventListener", function (type, fn, opts) {
		if (fn == null) return;
		var capture = opts !== null && typeof opts === "object" ? !!opts.capture : !!opts;
		var byType = onceWrappers.get(fn), key = type + (capture ? "/c" : "/b");
		if (byType && byType[key]) {
			nativeRemove.call(this, type, byType[key], capture);
			delete byType[key];
		}
		return nativeRemove.call(this, type, fn, capture);
	});
	var ET = function EventTarget() {
		if (!new.target) throw new TypeError("use new");
		SimpleTarget.call(this);
	};
	ET.prototype = Object.create(NativeET.prototype, { constructor: { value: ET, writable: true, configurable: true } });
	["addEventListener", "removeEventListener", "dispatchEvent"].forEach(function (k) { value(ET.prototype, k, SimpleTarget.prototype[k]); });
	value(G, "EventTarget", ET);
	/* instanceof EventTarget still holds for nodes and the window */
	Object.defineProperty(ET, Symbol.hasInstance, { value: function (o) {
		return o instanceof SimpleTarget || NativeET.prototype.isPrototypeOf(o) || ET.prototype.isPrototypeOf(o);
	} });
	ET.prototype.__proto__ = SimpleTarget.prototype;
}

/* ---- MutationObserver (on the DOM's mutation events) ----------------- */

var observers = [];
function MutationObserver(callback) {
	if (!new.target) throw new TypeError("use new");
	this._cb = callback;
	this._targets = [];
	this._records = [];
	this._scheduled = false;
}
MutationObserver.prototype.observe = function (target, opts) {
	opts = Object.assign({}, opts);
	if (opts.attributeFilter || opts.attributeOldValue) opts.attributes = true;
	if (opts.characterDataOldValue) opts.characterData = true;
	var self = this;
	this.disconnectFrom(target);
	var handlers = {
		DOMNodeInserted: function (e) { self._childList(target, opts, e, true); },
		DOMNodeRemoved: function (e) { self._childList(target, opts, e, false); },
		DOMAttrModified: function (e) { self._attr(target, opts, e); },
		DOMCharacterDataModified: function (e) { self._text(target, opts, e); }
	};
	for (var k in handlers) target.addEventListener(k, handlers[k], true);
	this._targets.push({ target: target, handlers: handlers });
	if (observers.indexOf(this) < 0) observers.push(this);
};
MutationObserver.prototype.disconnectFrom = function (target) {
	this._targets = this._targets.filter(function (t) {
		if (t.target !== target) return true;
		for (var k in t.handlers) t.target.removeEventListener(k, t.handlers[k], true);
		return false;
	});
};
MutationObserver.prototype.disconnect = function () {
	var self = this;
	this._targets.slice().forEach(function (t) { self.disconnectFrom(t.target); });
	this._records = [];
};
MutationObserver.prototype.takeRecords = function () {
	var r = this._records;
	this._records = [];
	return r;
};
MutationObserver.prototype._queue = function (rec) {
	this._records.push(Object.assign({ type: "", target: null, addedNodes: [], removedNodes: [], previousSibling: null,
		nextSibling: null, attributeName: null, attributeNamespace: null, oldValue: null }, rec));
	if (this._scheduled) return;
	this._scheduled = true;
	var self = this;
	queueMicrotask(function () {
		self._scheduled = false;
		var r = self.takeRecords();
		if (r.length) try { self._cb.call(self, r, self); } catch (err) { reportError(err); }
	});
};
MutationObserver.prototype._childList = function (root, opts, e, added) {
	if (!opts.childList) return;
	var node = e.target, parent = e.relatedNode || node.parentNode;
	if (!parent || (parent !== root && !opts.subtree)) return;
	this._queue({ type: "childList", target: parent, addedNodes: added ? [node] : [], removedNodes: added ? [] : [node],
		previousSibling: node.previousSibling, nextSibling: node.nextSibling });
};
MutationObserver.prototype._attr = function (root, opts, e) {
	if (!opts.attributes) return;
	var t = e.target, name = e.attrName;
	if (t !== root && !opts.subtree) return;
	if (opts.attributeFilter && opts.attributeFilter.indexOf(name) < 0) return;
	this._queue({ type: "attributes", target: t, attributeName: name, oldValue: opts.attributeOldValue ? e.prevValue : null });
};
MutationObserver.prototype._text = function (root, opts, e) {
	if (!opts.characterData) return;
	var t = e.target;
	if (t !== root && !opts.subtree) return;
	this._queue({ type: "characterData", target: t, oldValue: opts.characterDataOldValue ? e.prevValue : null });
};
value(G, "MutationObserver", MutationObserver);
value(G, "WebKitMutationObserver", MutationObserver);

/* Observers that only need the layout: nothing to report. */
function NullObserver(cb) { this._cb = cb; }
NullObserver.prototype.observe = function () {};
NullObserver.prototype.unobserve = function () {};
NullObserver.prototype.disconnect = function () {};
NullObserver.prototype.takeRecords = function () { return []; };
value(G, "ResizeObserver", NullObserver);
value(G, "PerformanceObserver", NullObserver);
/* IntersectionObserver: report everything as visible, once. */
function IntersectionObserver(cb, opts) { this._cb = cb; this.root = null; this.rootMargin = "0px"; this.thresholds = [0]; }
IntersectionObserver.prototype.observe = function (el) {
	var self = this;
	setTimeout(function () {
		try {
			self._cb([{ target: el, isIntersecting: true, intersectionRatio: 1, time: performanceNow(),
				boundingClientRect: el.getBoundingClientRect(), intersectionRect: el.getBoundingClientRect(),
				rootBounds: null }], self);
		} catch (err) { reportError(err); }
	}, 0);
};
IntersectionObserver.prototype.unobserve = function () {};
IntersectionObserver.prototype.disconnect = function () {};
IntersectionObserver.prototype.takeRecords = function () { return []; };
value(G, "IntersectionObserver", IntersectionObserver);

/* ---- window ------------------------------------------------------------- */

var start = Date.now();
function performanceNow() { return Date.now() - start; }
var marks = [];
value(G, "performance", {
	now: performanceNow,
	timeOrigin: start,
	timing: { navigationStart: start },
	mark: function (n) { marks.push({ name: n, entryType: "mark", startTime: performanceNow(), duration: 0 }); },
	measure: function () {},
	getEntries: function () { return marks.slice(); },
	getEntriesByName: function (n) { return marks.filter(function (m) { return m.name === n; }); },
	getEntriesByType: function (t) { return marks.filter(function (m) { return m.entryType === t; }); },
	clearMarks: function () { marks = []; },
	clearMeasures: function () {}
});
value(G, "queueMicrotask", function (fn) {
	Promise.resolve().then(function () { fn(); }).catch(reportError);
});
value(G, "requestAnimationFrame", function (fn) {
	return setTimeout(function () { fn(performanceNow()); }, 16);
});
value(G, "cancelAnimationFrame", function (id) { clearTimeout(id); });
value(G, "requestIdleCallback", function (fn) {
	return setTimeout(function () { fn({ didTimeout: false, timeRemaining: function () { return 10; } }); }, 1);
});
value(G, "cancelIdleCallback", function (id) { clearTimeout(id); });

var screenW = 1024, screenH = 768;
value(G, "screen", { width: screenW, height: screenH, availWidth: screenW, availHeight: screenH, colorDepth: 24, pixelDepth: 24,
	orientation: { type: "landscape-primary", angle: 0, addEventListener: function () {} } });
[["innerWidth", screenW], ["innerHeight", screenH], ["outerWidth", screenW], ["outerHeight", screenH],
 ["devicePixelRatio", 1], ["scrollX", 0], ["scrollY", 0], ["pageXOffset", 0], ["pageYOffset", 0],
 ["screenX", 0], ["screenY", 0], ["screenLeft", 0], ["screenTop", 0]].forEach(function (p) {
	Object.defineProperty(G, p[0], { value: p[1], writable: true, configurable: true, enumerable: true });
});
["scrollTo", "scroll", "scrollBy", "focus", "blur", "print", "stop", "moveTo", "moveBy", "resizeTo", "resizeBy", "postMessage"].forEach(function (k) {
	value(G, k, function () {});
});
value(G, "self", G);
value(G, "top", G);
value(G, "parent", G);
value(G, "frames", G);
value(G, "opener", null);
value(G, "frameElement", null);
value(G, "closed", false);
value(G, "isSecureContext", /^https:/.test(location.href));
Object.defineProperty(G, "origin", { get: function () { return new URL(location.href).origin; }, configurable: true });
value(G, "length", 0);
value(G, "confirm", function () { return false; });
value(G, "prompt", function () { return null; });
value(G, "open", function () { return null; });
value(G, "close", function () {});

value(G, "getComputedStyle", function (el) {
	/* Only inline styles are known to scripts. */
	var s = styleOf(el, true);
	return new Proxy(s, {
		get: function (t, k) {
			var v = Reflect.get(t, k);
			if (v === "" && k === "display") return el.hidden ? "none" : "block";
			if (v === "" && k === "visibility") return "visible";
			return v;
		},
		set: function () { return true; }
	});
});
value(G, "matchMedia", function (q) {
	q = String(q);
	var w = screenW, h = screenH;
	function test(cond) {
		var m;
		cond = cond.trim().toLowerCase();
		if (cond === "" || cond === "all" || cond === "screen") return true;
		if (cond === "print" || cond === "speech") return false;
		if ((m = /^\(\s*(min|max)-(width|height)\s*:\s*([\d.]+)(px|em|rem)?\s*\)$/.exec(cond))) {
			var v = parseFloat(m[3]) * (m[4] === "em" || m[4] === "rem" ? 16 : 1), have = m[2] === "width" ? w : h;
			return m[1] === "min" ? have >= v : have <= v;
		}
		if ((m = /^\(\s*orientation\s*:\s*(\w+)\s*\)$/.exec(cond))) return m[1] === "landscape";
		if ((m = /^\(\s*prefers-color-scheme\s*:\s*(\w+)\s*\)$/.exec(cond))) return m[1] === "light";
		if ((m = /^\(\s*prefers-reduced-motion\s*:\s*(\w+)\s*\)$/.exec(cond))) return m[1] === "reduce";
		if ((m = /^\(\s*(hover|any-hover)\s*:\s*(\w+)\s*\)$/.exec(cond))) return m[2] === "hover";
		if ((m = /^\(\s*(pointer|any-pointer)\s*:\s*(\w+)\s*\)$/.exec(cond))) return m[2] === "fine";
		return false;
	}
	var matches = q.split(",").some(function (part) {
		var p = part.trim(), neg = false;
		if (/^not\s/i.test(p)) { neg = true; p = p.slice(4); }
		p = p.replace(/^only\s+/i, "");
		var ok = p.split(/\s+and\s+/i).every(test);
		return neg ? !ok : ok;
	});
	var mql = new SimpleTarget();
	mql.matches = matches;
	mql.media = q;
	mql.onchange = null;
	mql.addListener = function () {};
	mql.removeListener = function () {};
	return mql;
});

/* Storage, kept for the page's lifetime */
function makeStorage() {
	var data = new Map();
	var api = {
		getItem: function (k) { k = String(k); return data.has(k) ? data.get(k) : null; },
		setItem: function (k, v) { data.set(String(k), String(v)); },
		removeItem: function (k) { data.delete(String(k)); },
		clear: function () { data.clear(); },
		key: function (i) { return Array.from(data.keys())[i] === undefined ? null : Array.from(data.keys())[i]; },
		get length() { return data.size; }
	};
	return new Proxy(api, {
		get: function (t, k) { return typeof k !== "string" || k in t ? Reflect.get(t, k) : (data.has(k) ? data.get(k) : undefined); },
		set: function (t, k, v) { if (k in t) return false; data.set(String(k), String(v)); return true; },
		deleteProperty: function (t, k) { data.delete(String(k)); return true; },
		has: function (t, k) { return k in t || data.has(String(k)); },
		ownKeys: function () { return Array.from(data.keys()); },
		getOwnPropertyDescriptor: function (t, k) {
			return data.has(k) ? { value: data.get(k), writable: true, enumerable: true, configurable: true } : undefined;
		}
	});
}
value(G, "localStorage", makeStorage());
value(G, "sessionStorage", makeStorage());

/* history: one entry; push/replace keep the state and the URL's text */
var historyState = null;
value(G, "history", {
	get length() { return 1; },
	get state() { return historyState; },
	scrollRestoration: "auto",
	pushState: function (s) { historyState = s; },
	replaceState: function (s) { historyState = s; },
	back: function () {}, forward: function () {}, go: function () {}
});

if (G.navigator) {
	var N = navigator;
	[["language", "en-US"], ["languages", ["en-US", "en"]], ["onLine", true], ["hardwareConcurrency", 1],
	 ["maxTouchPoints", 0], ["doNotTrack", null], ["webdriver", false], ["pdfViewerEnabled", false],
	 ["deviceMemory", 1]].forEach(function (p) {
		try { Object.defineProperty(N, p[0], { value: p[1], configurable: true, enumerable: true }); } catch (e) {}
	});
	try {
		Object.defineProperty(N, "sendBeacon", { value: function () { return false; }, configurable: true });
		Object.defineProperty(N, "clipboard", { value: { writeText: function () { return Promise.resolve(); },
			readText: function () { return Promise.resolve(""); } }, configurable: true });
		Object.defineProperty(N, "serviceWorker", { value: undefined, configurable: true });
	} catch (e) {}
}

/* ---- encoding ------------------------------------------------------------ */

var B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
value(G, "btoa", function (s) {
	s = String(s);
	var out = "";
	for (var i = 0; i < s.length; i += 3) {
		var a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
		if (a > 255 || b > 255 || c > 255) throw new (G.DOMException || Error)("btoa: character out of range", "InvalidCharacterError");
		var n = (a << 16) | ((b || 0) << 8) | (c || 0);
		out += B64[n >> 18 & 63] + B64[n >> 12 & 63] + (i + 1 < s.length ? B64[n >> 6 & 63] : "=") + (i + 2 < s.length ? B64[n & 63] : "=");
	}
	return out;
});
value(G, "atob", function (s) {
	s = String(s).replace(/[\s=]+/g, "");
	var out = "", bits = 0, acc = 0;
	for (var i = 0; i < s.length; i++) {
		var v = B64.indexOf(s[i] === "-" ? "+" : s[i] === "_" ? "/" : s[i]);
		if (v < 0) throw new (G.DOMException || Error)("atob: bad character", "InvalidCharacterError");
		acc = (acc << 6) | v;
		bits += 6;
		if (bits >= 8) { bits -= 8; out += String.fromCharCode(acc >> bits & 255); }
	}
	return out;
});

function TextEncoder() {}
TextEncoder.prototype.encoding = "utf-8";
TextEncoder.prototype.encode = function (s) {
	s = s === undefined ? "" : String(s);
	var out = [];
	for (var i = 0; i < s.length; i++) {
		var c = s.codePointAt(i);
		if (c > 0xffff) i++;
		if (c >= 0xd800 && c <= 0xdfff) c = 0xfffd;
		if (c < 0x80) out.push(c);
		else if (c < 0x800) out.push(0xc0 | c >> 6, 0x80 | c & 63);
		else if (c < 0x10000) out.push(0xe0 | c >> 12, 0x80 | c >> 6 & 63, 0x80 | c & 63);
		else out.push(0xf0 | c >> 18, 0x80 | c >> 12 & 63, 0x80 | c >> 6 & 63, 0x80 | c & 63);
	}
	return new Uint8Array(out);
};
TextEncoder.prototype.encodeInto = function (s, dest) {
	var b = this.encode(s), n = Math.min(b.length, dest.length);
	dest.set(b.subarray(0, n));
	return { read: s.length, written: n };
};
function TextDecoder(label) {
	this.encoding = String(label || "utf-8").toLowerCase();
	if (this.encoding === "utf8") this.encoding = "utf-8";
}
TextDecoder.prototype.decode = function (buf) {
	if (buf === undefined) return "";
	var b = buf instanceof Uint8Array ? buf : ArrayBuffer.isView(buf) ? new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength) : new Uint8Array(buf);
	var out = "";
	if (this.encoding !== "utf-8") {
		for (var j = 0; j < b.length; j++) out += String.fromCharCode(b[j]);
		return out;
	}
	for (var i = 0; i < b.length;) {
		var c = b[i++], n = 0, cp;
		if (c < 0x80) { out += String.fromCharCode(c); continue; }
		else if (c >= 0xf0) { cp = c & 7; n = 3; }
		else if (c >= 0xe0) { cp = c & 15; n = 2; }
		else if (c >= 0xc0) { cp = c & 31; n = 1; }
		else { out += "�"; continue; }
		for (; n > 0 && i < b.length && (b[i] & 0xc0) === 0x80; n--) cp = cp << 6 | (b[i++] & 63);
		out += n ? "�" : String.fromCodePoint(cp);
	}
	if (out.charCodeAt(0) === 0xfeff) out = out.slice(1);
	return out;
};
value(G, "TextEncoder", TextEncoder);
value(G, "TextDecoder", TextDecoder);

function CSSescape(s) {
	return String(s).replace(/([\0-\x1f\x7f]|^-?\d)|^-$|[^\0-\x1f\x7f-￿\w-]/g, function (ch, ctl) {
		if (ctl) return "\\" + ch.charCodeAt(ch.length - 1).toString(16) + " ";
		return "\\" + ch;
	});
}
if (G.CSS) { try { value(CSS, "escape", CSSescape); value(CSS, "supports", function () { return false; }); } catch (e) {} }
else value(G, "CSS", { escape: CSSescape, supports: function () { return false; } });

value(G, "structuredClone", function clone(v, seen) {
	seen = seen || new Map();
	if (v === null || typeof v !== "object") {
		if (typeof v === "function" || typeof v === "symbol") throw new (G.DOMException || Error)("could not be cloned", "DataCloneError");
		return v;
	}
	if (seen.has(v)) return seen.get(v);
	var out;
	if (v instanceof Date) out = new Date(v.getTime());
	else if (v instanceof RegExp) out = new RegExp(v.source, v.flags);
	else if (v instanceof Map) { out = new Map(); seen.set(v, out); v.forEach(function (x, k) { out.set(clone(k, seen), clone(x, seen)); }); return out; }
	else if (v instanceof Set) { out = new Set(); seen.set(v, out); v.forEach(function (x) { out.add(clone(x, seen)); }); return out; }
	else if (ArrayBuffer.isView(v)) out = new v.constructor(v);
	else if (v instanceof ArrayBuffer) out = v.slice(0);
	else if (Array.isArray(v)) { out = []; seen.set(v, out); v.forEach(function (x, i) { out[i] = clone(x, seen); }); return out; }
	else {
		out = {};
		seen.set(v, out);
		Object.keys(v).forEach(function (k) { out[k] = clone(v[k], seen); });
		return out;
	}
	seen.set(v, out);
	return out;
});

if (typeof G.DOMException !== "function" || !(function () { try { new G.DOMException("x"); return true; } catch (e) { return false; } })()) {
	var DOMException = function DOMException(message, name) {
		var e = new Error(message);
		Object.setPrototypeOf(e, DOMException.prototype);
		value(e, "name", name || "Error");
		return e;
	};
	DOMException.prototype = Object.create(Error.prototype, { constructor: { value: DOMException, writable: true, configurable: true } });
	value(G, "DOMException", DOMException);
}
value(G, "AbortController", function AbortController() {
	var signal = new SimpleTarget();
	signal.aborted = false;
	signal.reason = undefined;
	signal.onabort = null;
	signal.throwIfAborted = function () { if (this.aborted) throw this.reason; };
	this.signal = signal;
	this.abort = function (reason) {
		if (signal.aborted) return;
		signal.aborted = true;
		signal.reason = reason === undefined ? new DOMException("aborted", "AbortError") : reason;
		signal.dispatchEvent(new Event("abort"));
	};
});

/* ---- URL and URLSearchParams ------------------------------------------------ */

function URLSearchParams(init) {
	if (!new.target) throw new TypeError("use new");
	value(this, "_list", []);
	value(this, "_url", null);
	if (init == null) return;
	if (typeof init === "object") {
		if (typeof init[Symbol.iterator] === "function") {
			for (var pair of init) this._list.push([String(pair[0]), String(pair[1])]);
		} else {
			for (var k in init) if (hasOwn.call(init, k)) this._list.push([k, String(init[k])]);
		}
		return;
	}
	this._parse(String(init));
}
function decodeForm(s) {
	try { return decodeURIComponent(s.replace(/\+/g, " ")); } catch (e) { return s; }
}
function encodeForm(s) {
	return encodeURIComponent(s).replace(/%20/g, "+").replace(/[!'()~]/g, function (c) {
		return "%" + c.charCodeAt(0).toString(16).toUpperCase();
	});
}
var USP = URLSearchParams.prototype;
USP._parse = function (s) {
	this._list.length = 0;
	if (s[0] === "?") s = s.slice(1);
	var self = this;
	s.split("&").forEach(function (part) {
		if (!part) return;
		var i = part.indexOf("=");
		self._list.push(i < 0 ? [decodeForm(part), ""] : [decodeForm(part.slice(0, i)), decodeForm(part.slice(i + 1))]);
	});
};
USP._update = function () { if (this._url) this._url._query = this.toString(); };
USP.append = function (k, v) { this._list.push([String(k), String(v)]); this._update(); };
USP.delete = function (k) { k = String(k); this._list = this._list.filter(function (p) { return p[0] !== k; }); this._update(); };
USP.get = function (k) { k = String(k); for (var i = 0; i < this._list.length; i++) if (this._list[i][0] === k) return this._list[i][1]; return null; };
USP.getAll = function (k) { k = String(k); return this._list.filter(function (p) { return p[0] === k; }).map(function (p) { return p[1]; }); };
USP.has = function (k) { return this.get(k) !== null; };
USP.set = function (k, v) {
	k = String(k);
	var found = false;
	this._list = this._list.filter(function (p) {
		if (p[0] !== k) return true;
		if (found) return false;
		found = true;
		p[1] = String(v);
		return true;
	});
	if (!found) this._list.push([k, String(v)]);
	this._update();
};
USP.sort = function () { this._list.sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; }); this._update(); };
USP.forEach = function (fn, self) { var s = this; this._list.slice().forEach(function (p) { fn.call(self, p[1], p[0], s); }); };
USP.keys = function* () { for (var p of this._list) yield p[0]; };
USP.values = function* () { for (var p of this._list) yield p[1]; };
USP.entries = function* () { for (var p of this._list) yield [p[0], p[1]]; };
USP[Symbol.iterator] = USP.entries;
USP.toString = function () { return this._list.map(function (p) { return encodeForm(p[0]) + "=" + encodeForm(p[1]); }).join("&"); };
Object.defineProperty(USP, "size", { get: function () { return this._list.length; } });

var defaultPorts = { "http:": "80", "https:": "443", "ftp:": "21", "ws:": "80", "wss:": "443" };
function isSpecial(p) { return hasOwn.call(defaultPorts, p) || p === "file:"; }

function normalisePath(path) {
	var out = [];
	path.split("/").forEach(function (seg, i, all) {
		if (seg === "..") { if (out.length > 1) out.pop(); if (i === all.length - 1) out.push(""); }
		else if (seg === ".") { if (i === all.length - 1) out.push(""); }
		else out.push(seg);
	});
	var p = out.join("/");
	return p[0] === "/" ? p : "/" + p;
}

function URL(url, base) {
	if (!new.target) throw new TypeError("use new");
	url = String(url).trim();
	var m = /^([a-zA-Z][a-zA-Z0-9+.-]*):(.*)$/.exec(url);
	if (m) {
		this._protocol = m[1].toLowerCase() + ":";
		this._parseRest(m[2]);
	} else {
		if (base === undefined) throw new TypeError("Invalid URL: " + url);
		var b = base instanceof URL ? base : new URL(String(base));
		this._protocol = b._protocol;
		if (/^[\/\\]{2}/.test(url)) {
			this._parseRest(url);
		} else {
			this._username = b._username; this._password = b._password;
			this._hostname = b._hostname; this._port = b._port;
			this._opaque = b._opaque;
			var hash = null, query = null, i = url.indexOf("#");
			if (i >= 0) { hash = url.slice(i + 1); url = url.slice(0, i); }
			i = url.indexOf("?");
			if (i >= 0) { query = url.slice(i + 1); url = url.slice(0, i); }
			if (url === "") {
				this._path = b._path;
				this._query = query === null ? b._query : query;
			} else if (url[0] === "/" || url[0] === "\\") {
				this._path = normalisePath(url.replace(/\\/g, "/"));
				this._query = query;
			} else {
				var dir = b._path.slice(0, b._path.lastIndexOf("/") + 1);
				this._path = normalisePath(dir + url);
				this._query = query;
			}
			this._fragment = hash;
		}
	}
	var sp = new URLSearchParams(this._query || "");
	sp._url = this;
	value(this, "_params", sp);
}
var UP = URL.prototype;
UP._parseRest = function (rest) {
	var hash = null, query = null, i = rest.indexOf("#");
	if (i >= 0) { hash = rest.slice(i + 1); rest = rest.slice(0, i); }
	i = rest.indexOf("?");
	if (i >= 0) { query = rest.slice(i + 1); rest = rest.slice(0, i); }
	this._username = ""; this._password = ""; this._hostname = ""; this._port = ""; this._opaque = false;
	if (isSpecial(this._protocol) || /^[\/\\]{2}/.test(rest)) {
		rest = rest.replace(/\\/g, "/");
		/* file: has an authority only after "//" (file:///x: none) */
		if (this._protocol === "file:") rest = /^\/\//.test(rest) ? rest.slice(2) : rest;
		else rest = rest.replace(/^\/*/, "");
		var slash = rest.indexOf("/");
		var auth = slash < 0 ? rest : rest.slice(0, slash);
		var path = slash < 0 ? "/" : rest.slice(slash);
		var at = auth.lastIndexOf("@");
		if (at >= 0) {
			var cred = auth.slice(0, at);
			auth = auth.slice(at + 1);
			var c = cred.indexOf(":");
			this._username = c < 0 ? cred : cred.slice(0, c);
			this._password = c < 0 ? "" : cred.slice(c + 1);
		}
		var pm = /^(\[[^\]]*\]|[^:]*)(?::(\d*))?$/.exec(auth);
		if (!pm) throw new TypeError("Invalid URL");
		this._hostname = pm[1].toLowerCase();
		this._port = pm[2] && pm[2] !== defaultPorts[this._protocol] ? String(parseInt(pm[2], 10)) : "";
		if (this._protocol !== "file:" && isSpecial(this._protocol) && !this._hostname) throw new TypeError("Invalid URL");
		this._path = normalisePath(path);
	} else {
		this._opaque = true;
		this._path = rest;
	}
	this._query = query;
	this._fragment = hash;
};
function urlAccessor(name, get, set) {
	Object.defineProperty(UP, name, { get: get, set: set, configurable: true, enumerable: true });
}
urlAccessor("protocol", function () { return this._protocol; }, function (v) {
	v = String(v).replace(/:.*$/, "").toLowerCase();
	if (/^[a-z][a-z0-9+.-]*$/.test(v)) this._protocol = v + ":";
});
urlAccessor("username", function () { return this._username; }, function (v) { this._username = String(v); });
urlAccessor("password", function () { return this._password; }, function (v) { this._password = String(v); });
urlAccessor("hostname", function () { return this._hostname; }, function (v) { this._hostname = String(v).toLowerCase(); });
urlAccessor("port", function () { return this._port; }, function (v) {
	v = String(v).replace(/\D.*$/, "");
	this._port = v === defaultPorts[this._protocol] ? "" : v;
});
urlAccessor("host", function () { return this._hostname + (this._port ? ":" + this._port : ""); }, function (v) {
	var m = /^([^:]*)(?::(\d*))?$/.exec(String(v));
	if (m) { this.hostname = m[1]; if (m[2] !== undefined) this.port = m[2]; }
});
urlAccessor("origin", function () {
	if (!isSpecial(this._protocol) || this._protocol === "file:") return "null";
	return this._protocol + "//" + this.host;
});
urlAccessor("pathname", function () { return this._path; }, function (v) {
	if (!this._opaque) this._path = normalisePath(String(v));
});
urlAccessor("search", function () { return this._query ? "?" + this._query : ""; }, function (v) {
	v = String(v);
	this._query = v === "" ? null : v.replace(/^\?/, "");
	this._params._parse(this._query || "");
});
urlAccessor("searchParams", function () { return this._params; });
urlAccessor("hash", function () { return this._fragment ? "#" + this._fragment : ""; }, function (v) {
	v = String(v);
	this._fragment = v === "" ? null : v.replace(/^#/, "");
});
urlAccessor("href", function () {
	var s = this._protocol;
	if (!this._opaque) {
		s += "//";
		if (this._username || this._password) s += this._username + (this._password ? ":" + this._password : "") + "@";
		s += this.host;
	}
	s += this._path;
	if (this._query !== null && this._query !== undefined) s += "?" + this._query;
	if (this._fragment !== null && this._fragment !== undefined) s += "#" + this._fragment;
	return s;
}, function (v) {
	var u = new URL(String(v));
	for (var k of ["_protocol", "_username", "_password", "_hostname", "_port", "_path", "_query", "_fragment", "_opaque"]) this[k] = u[k];
	this._params._parse(this._query || "");
});
UP.toString = function () { return this.href; };
UP.toJSON = function () { return this.href; };
URL.canParse = function (u, b) { try { new URL(u, b); return true; } catch (e) { return false; } };
URL.parse = function (u, b) { try { return new URL(u, b); } catch (e) { return null; } };
URL.createObjectURL = function () { return "blob:null"; };
URL.revokeObjectURL = function () {};
value(G, "URL", URL);
value(G, "webkitURL", URL);
value(G, "URLSearchParams", URLSearchParams);


/* ---- networking: fetch() and XMLHttpRequest ---------------------------------
 *
 * Requests go through NetSurf's cache (cookies included) via the browser's
 * native __cykosFetch. GET, HEAD and POST (with a URL-encoded or text body)
 * are supported; custom request headers are not sent. Reading a response
 * from another origin needs CORS approval (Access-Control-Allow-Origin);
 * pages from the network cannot read file: URLs. Those rules are enforced by
 * the native side (dukky.c), which page scripts cannot influence; the checks
 * here only make the errors clearer.
 */

var nativeFetch = G.__cykosFetch, nativeAbort = G.__cykosFetchAbort;
try { delete G.__cykosFetch; delete G.__cykosFetchAbort; } catch (e) {}

/* The page's own URL, parsed here (NetSurf's Location parts differ). */
function pageURL() { return new URL(location.href); }
function sameOrigin(u) {
	var p = pageURL();
	if (u.protocol === "file:" || p.protocol === "file:") return u.protocol === p.protocol;
	return u.protocol === p.protocol && u.host === p.host;
}

/* Starts a request; done(error) or done(null, response record). */
function startRequest(method, url, body, done) {
	var u;
	try { u = new URL(url, docURL()); } catch (e) {
		setTimeout(function () { done(new TypeError("Failed to fetch: bad URL " + url)); }, 0);
		return -1;
	}
	if (!/^(https?|file|data):$/.test(u.protocol) || (u.protocol === "file:" && pageURL().protocol !== "file:") || !nativeFetch) {
		setTimeout(function () { done(new TypeError("Failed to fetch " + u.href)); }, 0);
		return -1;
	}
	u.hash = "";
	try {
		return nativeFetch(method, u.href, body, function (err, finalURL, headers, text, buf) {
			if (err) { done(new TypeError("Failed to fetch " + u.href + ": " + err)); return; }
			var fu;
			try { fu = new URL(finalURL || u.href); } catch (e) { fu = u; }
			var cors = !sameOrigin(fu);
			if (cors) {
				var acao = headers["Access-Control-Allow-Origin"];
				if (u.protocol !== "data:" && acao !== "*" && acao !== pageURL().origin) {
					done(new TypeError("Failed to fetch " + u.href + ": blocked by CORS policy"));
					return;
				}
			}
			done(null, { url: fu.href, headers: headers, text: text, buffer: buf, status: 200,
				     statusText: "OK", redirected: fu.href !== u.href, type: cors ? "cors" : "basic" });
		});
	} catch (e) {
		setTimeout(function () { done(new TypeError("Failed to fetch " + u.href + ": " + e.message)); }, 0);
		return -1;
	}
}

function Headers(init) {
	if (!new.target) throw new TypeError("use new");
	value(this, "_map", new Map());
	if (init == null) return;
	if (init instanceof Headers) init.forEach(function (v, k) { this.append(k, v); }, this);
	else if (typeof init[Symbol.iterator] === "function") for (var p of init) this.append(p[0], p[1]);
	else for (var k in init) if (hasOwn.call(init, k)) this.append(k, init[k]);
}
var HP = Headers.prototype;
HP.append = function (k, v) {
	k = String(k).toLowerCase(); v = String(v).trim();
	this._map.set(k, this._map.has(k) ? this._map.get(k) + ", " + v : v);
};
HP.set = function (k, v) { this._map.set(String(k).toLowerCase(), String(v).trim()); };
HP.get = function (k) { k = String(k).toLowerCase(); return this._map.has(k) ? this._map.get(k) : null; };
HP.has = function (k) { return this._map.has(String(k).toLowerCase()); };
HP.delete = function (k) { this._map.delete(String(k).toLowerCase()); };
HP.forEach = function (fn, self) {
	var m = this._map, h = this;
	Array.from(m.keys()).sort().forEach(function (k) { fn.call(self, m.get(k), k, h); });
};
HP.entries = function* () { for (var k of Array.from(this._map.keys()).sort()) yield [k, this._map.get(k)]; };
HP.keys = function* () { for (var e of this.entries()) yield e[0]; };
HP.values = function* () { for (var e of this.entries()) yield e[1]; };
HP[Symbol.iterator] = HP.entries;
HP.getSetCookie = function () { return []; };

function bodyToString(body) {
	if (body == null) return null;
	if (typeof body === "string") return body;
	if (body instanceof URLSearchParams) return body.toString();
	if (body instanceof FormData) return body._encode();
	if (body instanceof Blob) return body._text;
	if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) return new TextDecoder().decode(body);
	return String(body);
}

function Blob(parts, opts) {
	if (!new.target) throw new TypeError("use new");
	var text = "";
	(parts || []).forEach(function (p) {
		if (p instanceof Blob) text += p._text;
		else if (p instanceof ArrayBuffer || ArrayBuffer.isView(p)) text += new TextDecoder("latin1").decode(p);
		else text += String(p);
	});
	value(this, "_text", text);
	this.type = opts && opts.type ? String(opts.type).toLowerCase() : "";
}
Object.defineProperty(Blob.prototype, "size", { get: function () { return new TextEncoder().encode(this._text).length; } });
Blob.prototype.text = function () { return Promise.resolve(this._text); };
Blob.prototype.arrayBuffer = function () { return Promise.resolve(new TextEncoder().encode(this._text).buffer); };
Blob.prototype.slice = function (a, b, type) { return new Blob([this._text.slice(a, b)], { type: type || "" }); };
function File(parts, name, opts) {
	if (!new.target) throw new TypeError("use new");
	var b = new Blob(parts, opts);
	Object.setPrototypeOf(b, File.prototype);
	b.name = String(name);
	b.lastModified = opts && opts.lastModified || Date.now();
	return b;
}
File.prototype = Object.create(Blob.prototype, { constructor: { value: File, writable: true, configurable: true } });
value(G, "Blob", Blob);
value(G, "File", File);

function FormData(form) {
	if (!new.target) throw new TypeError("use new");
	value(this, "_list", []);
	if (form && form.querySelectorAll) {
		var self = this;
		form.querySelectorAll("input,select,textarea").forEach(function (el) {
			var name = el.getAttribute("name"), type = (el.getAttribute("type") || "").toLowerCase();
			if (!name || el.disabled) return;
			if ((type === "checkbox" || type === "radio") && !el.checked) return;
			if (type === "submit" || type === "button" || type === "reset" || type === "image" || type === "file") return;
			if (el.nodeName === "SELECT") {
				el.options.forEach(function (o) { if (o.selected) self.append(name, o.value); });
				return;
			}
			self.append(name, el.value == null ? "" : el.value);
		});
	}
}
var FDP = FormData.prototype;
FDP.append = function (k, v) { this._list.push([String(k), v instanceof Blob ? v : String(v)]); };
FDP.set = function (k, v) { this.delete(k); this.append(k, v); };
FDP.get = function (k) { k = String(k); for (var p of this._list) if (p[0] === k) return p[1]; return null; };
FDP.getAll = function (k) { k = String(k); return this._list.filter(function (p) { return p[0] === k; }).map(function (p) { return p[1]; }); };
FDP.has = function (k) { return this.get(k) !== null; };
FDP.delete = function (k) { k = String(k); this._list = this._list.filter(function (p) { return p[0] !== k; }); };
FDP.forEach = function (fn, self) { var f = this; this._list.forEach(function (p) { fn.call(self, p[1], p[0], f); }); };
FDP.entries = function* () { for (var p of this._list) yield [p[0], p[1]]; };
FDP.keys = function* () { for (var p of this._list) yield p[0]; };
FDP.values = function* () { for (var p of this._list) yield p[1]; };
FDP[Symbol.iterator] = FDP.entries;
FDP._encode = function () {
	return this._list.map(function (p) {
		return encodeForm(p[0]) + "=" + encodeForm(p[1] instanceof Blob ? p[1]._text : p[1]);
	}).join("&");
};
value(G, "FormData", FormData);

function Response(body, init) {
	if (!new.target) throw new TypeError("use new");
	init = init || {};
	var text = body == null ? "" : bodyToString(body);
	this._init(text, null, init.status === undefined ? 200 : init.status, init.statusText || "", new Headers(init.headers), "", "default");
}
var RP = Response.prototype;
RP._init = function (text, buffer, status, statusText, headers, url, type) {
	value(this, "_text", text);
	value(this, "_buffer", buffer);
	value(this, "_used", false);
	this.status = status;
	this.statusText = statusText;
	this.ok = status >= 200 && status < 300;
	this.headers = headers;
	this.url = url;
	this.type = type;
	this.redirected = false;
	this.body = null;
};
Object.defineProperty(RP, "bodyUsed", { get: function () { return this._used; } });
RP._consume = function () {
	if (this._used) return Promise.reject(new TypeError("body already used"));
	this._used = true;
	return Promise.resolve(this);
};
RP.text = function () { return this._consume().then(function (r) { return r._text; }); };
RP.json = function () { return this.text().then(JSON.parse); };
RP.arrayBuffer = function () {
	return this._consume().then(function (r) { return r._buffer ? r._buffer.slice(0) : new TextEncoder().encode(r._text).buffer; });
};
RP.bytes = function () { return this.arrayBuffer().then(function (b) { return new Uint8Array(b); }); };
RP.blob = function () {
	var type = this.headers.get("content-type") || "";
	return this._consume().then(function (r) {
		return r._buffer ? new Blob([new Uint8Array(r._buffer)], { type: type }) : new Blob([r._text], { type: type });
	});
};
RP.formData = function () {
	return this.text().then(function (t) {
		var f = new FormData();
		new URLSearchParams(t).forEach(function (v, k) { f.append(k, v); });
		return f;
	});
};
RP.clone = function () {
	if (this._used) throw new TypeError("body already used");
	var r = Object.create(Response.prototype);
	r._init(this._text, this._buffer, this.status, this.statusText, new Headers(this.headers), this.url, this.type);
	r.redirected = this.redirected;
	return r;
};
Response.error = function () { var r = new Response(null, { status: 0 }); r.type = "error"; r.ok = false; return r; };
Response.json = function (data, init) {
	init = Object.assign({}, init);
	var h = new Headers(init.headers);
	if (!h.has("content-type")) h.set("content-type", "application/json");
	init.headers = h;
	return new Response(JSON.stringify(data), init);
};
Response.redirect = function (url, status) { return new Response(null, { status: status || 302, headers: { location: String(url) } }); };

function Request(input, init) {
	if (!new.target) throw new TypeError("use new");
	init = init || {};
	if (input instanceof Request) {
		this.url = input.url; this.method = input.method; this.headers = new Headers(input.headers);
		value(this, "_body", input._body);
	} else {
		this.url = new URL(String(input), docURL()).href;
		this.method = "GET";
		this.headers = new Headers();
		value(this, "_body", null);
	}
	if (init.method) this.method = String(init.method).toUpperCase();
	if (init.headers) this.headers = new Headers(init.headers);
	if (init.body !== undefined) this._body = init.body;
	this.signal = init.signal || null;
	this.credentials = init.credentials || "same-origin";
	this.mode = init.mode || "cors";
	this.cache = init.cache || "default";
	this.redirect = init.redirect || "follow";
	this.referrer = "about:client";
}
Request.prototype.clone = function () { return new Request(this); };
Request.prototype.text = function () { return Promise.resolve(bodyToString(this._body) || ""); };
Request.prototype.json = function () { return this.text().then(JSON.parse); };

value(G, "Headers", Headers);
value(G, "Response", Response);
value(G, "Request", Request);
value(G, "fetch", function fetch(input, init) {
	var req;
	try { req = new Request(input, init); } catch (e) { return Promise.reject(e); }
	var signal = req.signal;
	if (signal && signal.aborted) return Promise.reject(signal.reason || new DOMException("aborted", "AbortError"));
	return new Promise(function (resolve, reject) {
		var finished = false;
		var id = startRequest(req.method, req.url, bodyToString(req._body), function (err, rec) {
			if (finished) return;
			finished = true;
			if (err) { reject(err); return; }
			var r = Object.create(Response.prototype);
			r._init(req.method === "HEAD" ? "" : rec.text, req.method === "HEAD" ? null : rec.buffer, rec.status, rec.statusText,
				new Headers(rec.headers), rec.url, rec.type);
			r.redirected = rec.redirected;
			resolve(r);
		});
		if (signal) signal.addEventListener("abort", function () {
			if (finished) return;
			finished = true;
			if (id >= 0 && nativeAbort) nativeAbort(id);
			reject(signal.reason || new DOMException("aborted", "AbortError"));
		});
	});
});

function XMLHttpRequest() {
	if (!new.target) throw new TypeError("use new");
	SimpleTarget.call(this);
	this.readyState = 0;
	this.status = 0;
	this.statusText = "";
	this.responseType = "";
	this.responseURL = "";
	this.timeout = 0;
	this.withCredentials = false;
	this.upload = new SimpleTarget();
	value(this, "_rec", null);
	value(this, "_id", -1);
	value(this, "_method", "GET");
	value(this, "_url", "");
	value(this, "_send", false);
	value(this, "_timer", null);
	value(this, "_headers", new Headers());
}
XMLHttpRequest.prototype = Object.create(SimpleTarget.prototype, { constructor: { value: XMLHttpRequest, writable: true, configurable: true } });
["UNSENT", "OPENED", "HEADERS_RECEIVED", "LOADING", "DONE"].forEach(function (k, i) {
	value(XMLHttpRequest, k, i);
	value(XMLHttpRequest.prototype, k, i);
});
var XP = XMLHttpRequest.prototype;
XP._fire = function (type, extra) {
	var e = new ProgressEvent(type, Object.assign({ lengthComputable: false, loaded: 0, total: 0 }, extra));
	this.dispatchEvent(e);
};
XP._state = function (s) { this.readyState = s; this._fire("readystatechange"); };
XP.open = function (method, url) {
	this.abort();
	this._method = String(method).toUpperCase();
	this._url = String(url);
	this._rec = null;
	this._headers = new Headers();
	this.status = 0;
	this.statusText = "";
	this.responseURL = "";
	this._state(1);
};
XP.setRequestHeader = function (k, v) {
	if (this.readyState !== 1 || this._send) throw new DOMException("bad state", "InvalidStateError");
	this._headers.append(k, v);
};
XP.overrideMimeType = function () {};
XP.send = function (body) {
	if (this.readyState !== 1 || this._send) throw new DOMException("bad state", "InvalidStateError");
	var self = this;
	this._send = true;
	this._fire("loadstart");
	if (this.timeout > 0) {
		this._timer = setTimeout(function () {
			if (!self._send) return;
			self._finish(null, "timeout");
		}, this.timeout);
	}
	this._id = startRequest(this._method, this._url, this._method === "GET" || this._method === "HEAD" ? null : bodyToString(body),
		function (err, rec) { if (self._send) self._finish(rec, err ? "error" : null); });
};
XP._finish = function (rec, failure) {
	this._send = false;
	if (this._timer) { clearTimeout(this._timer); this._timer = null; }
	if (failure) {
		if (this._id >= 0 && nativeAbort) nativeAbort(this._id);
		this._id = -1;
		this.status = 0;
		this._state(4);
		this._fire(failure);
		this._fire("loadend");
		return;
	}
	this._id = -1;
	this._rec = rec;
	this.status = rec.status;
	this.statusText = rec.statusText;
	this.responseURL = rec.url;
	this._state(2);
	this._state(3);
	var n = rec.text.length;
	this._fire("progress", { lengthComputable: true, loaded: n, total: n });
	this._state(4);
	this._fire("load", { lengthComputable: true, loaded: n, total: n });
	this._fire("loadend", { lengthComputable: true, loaded: n, total: n });
};
XP.abort = function () {
	if (!this._send) return;
	this._send = false;
	if (this._timer) { clearTimeout(this._timer); this._timer = null; }
	if (this._id >= 0 && nativeAbort) nativeAbort(this._id);
	this._id = -1;
	this.readyState = 4;
	this._fire("readystatechange");
	this._fire("abort");
	this._fire("loadend");
	this.readyState = 0;
};
XP.getResponseHeader = function (k) {
	if (!this._rec) return null;
	var want = String(k).toLowerCase(), h = this._rec.headers;
	for (var name in h) if (name.toLowerCase() === want) return h[name];
	return null;
};
XP.getAllResponseHeaders = function () {
	if (!this._rec) return "";
	var h = this._rec.headers;
	return Object.keys(h).map(function (k) { return k.toLowerCase() + ": " + h[k] + "\r\n"; }).join("");
};
Object.defineProperty(XP, "responseText", { get: function () {
	if (this.responseType !== "" && this.responseType !== "text") throw new DOMException("bad responseType", "InvalidStateError");
	return this._rec && this.readyState >= 3 ? this._rec.text : "";
} });
Object.defineProperty(XP, "responseXML", { get: function () { return null; } });
Object.defineProperty(XP, "response", { get: function () {
	if (!this._rec || this.readyState !== 4) return this.responseType === "" || this.responseType === "text" ? "" : null;
	switch (this.responseType) {
	case "json": try { return JSON.parse(this._rec.text); } catch (e) { return null; }
	case "arraybuffer": return this._rec.buffer;
	case "blob": return new Blob([new Uint8Array(this._rec.buffer)], { type: this.getResponseHeader("content-type") || "" });
	case "document": return null;
	default: return this._rec.text;
	}
} });
value(G, "XMLHttpRequest", XMLHttpRequest);

})(globalThis);
