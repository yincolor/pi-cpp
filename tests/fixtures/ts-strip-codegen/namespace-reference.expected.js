var N;
(function (N) {
    N.flag = true;
    N.v = N.flag ? 1 : 2;
    N.obj = { flag: N.flag, k: N.flag };
    N.counter = 0;
    N.bump = () => { N.counter++; };
})(N || (N = {}));
