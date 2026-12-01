"""Cartesian product of the scalar lists in a suite gridsearch block.

A list of numbers or strings is one knob. A list of mappings, such as
minimum-cores, is fixed and copied into every combination.
"""

import itertools


def expand(tree):
    """Return one concrete value per combination. A tree with no lists yields one."""
    if _axis(tree):
        return list(tree)
    if isinstance(tree, dict):
        keys = list(tree)
        choices = [expand(tree[key]) for key in keys]
        return [
            {key: value for key, value in zip(keys, picked)}
            for picked in itertools.product(*choices)
        ]
    if isinstance(tree, list):
        choices = [expand(item) for item in tree]
        return [list(picked) for picked in itertools.product(*choices)]
    return [tree]


def axes(tree):
    """(path, values) for every knob, in walk order. path is a tuple of keys."""
    found = []
    _walk(tree, (), found)
    return found


def suffix(tree, chosen):
    """File-name piece naming the value picked for each knob."""
    parts = []
    for path, _values in axes(tree):
        parts.append(f"{path[-1]}-{_at(chosen, path)}")
    return "_".join(parts)


def _axis(value):
    return isinstance(value, list) and bool(value) and all(_scalar(item) for item in value)


def _scalar(value):
    return not isinstance(value, (dict, list))


def _walk(tree, path, found):
    if _axis(tree):
        found.append((path, list(tree)))
        return
    if isinstance(tree, dict):
        for key, value in tree.items():
            _walk(value, path + (key,), found)
    elif isinstance(tree, list):
        for index, value in enumerate(tree):
            _walk(value, path + (index,), found)


def _at(tree, path):
    for key in path:
        tree = tree[key]
    return tree
