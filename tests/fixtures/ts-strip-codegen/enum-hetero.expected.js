var Mixed;
(function (Mixed) {
    Mixed[Mixed["A"] = 1] = "A";
    Mixed["B"] = "b";
    Mixed[Mixed["C"] = 3] = "C";
})(Mixed || (Mixed = {}));
