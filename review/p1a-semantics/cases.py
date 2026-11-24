"""시제품과 소형 모델 양쪽으로 전달할 고정된 소유권 항."""

CASES = {
    "argument-order": (("add", (("left", 7), ("right", 3))),),
    "move": (("own", "first"), ("move", "second", "first"), ("use", "second")),
    "use-after-move": (("own", "first"), ("move", "second", "first"), ("use", "first")),
    "normal-scope": (("own", "outer"), ("block", (("own", "first"), ("own", "last"))),
                     ("use", "outer")),
    "panic-scope": (("own", "outer"), ("block", (("own", "first"), ("own", "last"), ("panic",))),
                    ("use", "outer")),
}
