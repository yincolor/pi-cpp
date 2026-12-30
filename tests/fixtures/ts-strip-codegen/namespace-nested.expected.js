var Outer;
(function (Outer) {
    Outer.x = 1;
    let Inner;
    (function (Inner) {
        function f() { return Outer.x; }
        Inner.f = f;
    })(Inner = Outer.Inner || (Outer.Inner = {}));
})(Outer || (Outer = {}));
