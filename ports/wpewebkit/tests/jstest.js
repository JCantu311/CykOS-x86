let failed = 0;
function check(c, what) { if (!c) { print("FAIL " + what); failed++; } }
class Shape { constructor(n) { this.n = n; } area() { return 0; } static make(n) { return new Square(n); } }
class Square extends Shape { area() { return this.n * this.n; } }
check(Shape.make(7).area() === 49, "classes");
function* gen() { yield 1; yield 2; yield 3; }
check([...gen()].reduce((a, b) => a + b) === 6, "generators/spread");
check(2n ** 100n === 1267650600228229401496703205376n, "BigInt");
check(/(?<y>\d{4})-(?<m>\d\d)/u.exec("on 2026-12").groups.m === "12", "regexp named groups");
check("straße".toUpperCase() === "STRASSE", "unicode case mapping");
check(new Intl.NumberFormat("de-DE").format(1234567.891) === "1.234.567,891", "Intl.NumberFormat");
check(new Intl.DateTimeFormat("en-US", { timeZone: "UTC", dateStyle: "long" }).format(new Date(0)) === "January 1, 1970", "Intl.DateTimeFormat");
check(["b", "ä", "a"].sort(new Intl.Collator("de").compare).join("") === "aäb", "Intl.Collator");
check(new Intl.Segmenter("en", { granularity: "word" }).segment("Hello wide world").containing(7).segment === "wide", "Intl.Segmenter");
check(JSON.stringify({ a: [1, { b: 2 }] }) === '{"a":[1,{"b":2}]}', "JSON");
const m = new Map([[1, "x"]]); const ws = new WeakRef(m);
check(m.get(1) === "x" && ws.deref() === m, "Map/WeakRef");
const ta = new Float64Array([1.5, 2.5]); check(ta.reduce((a, b) => a + b) === 4, "typed arrays");
check([3, 1, 2].toSorted().join() === "1,2,3" && Object.groupBy([1, 2, 3], x => x % 2 ? "odd" : "even").odd.length === 2, "ES2023+ methods");
let t0 = Date.now(), s = 0;
for (let i = 0; i < 3e6; i++) s += i % 7;
const ms = Date.now() - t0;
check(s === 8999994, "loop result");
let order = [];
(async () => { order.push(1); await null; order.push(3); })();
order.push(2);
Promise.resolve().then(() => Promise.resolve()).then(() => {
    check(order.join() === "1,2,3", "async/await ordering");
    try { null.x; } catch (e) { check(e instanceof TypeError, "exceptions"); }
    print("loop 3e6 iterations: " + ms + " ms");
    print("jstest: " + failed + " failed");
});
