var N;
(function (N) {
    function f() { return 1; }
    N.f = f;
    class C {
        m() { return 1; }
    }
    N.C = C;
    let E;
    (function (E) {
        E[E["A"] = 0] = "A";
    })(E = N.E || (N.E = {}));
})(N || (N = {}));
