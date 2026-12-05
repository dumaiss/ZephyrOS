#!/usr/bin/env python3
"""Shared host-test helpers for synthetic linker maps and constant parsing.

  * evaluate/parse_c_header/parse_asm_inc: tiny C and assembly constant
    readers used against include/ and platform/ headers.
  * make_map: builder for a synthetic ROMFS-boot linker map that mapcheck
    accepts, used by the layout regression tests.
  * layout_context: apply a generated memory.inc/irq.inc for one check.

Run with: make test
"""

import os
import re
import sys
import unittest
import contextlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import mapcheck  # noqa: E402

PLATFORM_DIR = os.path.join(ROOT, "platform", "zephyr80mk2")
HARDWARE_H = os.path.join(PLATFORM_DIR, "public", "hardware.h")
HARDWARE_INC = os.path.join(PLATFORM_DIR, "public", "hardware.inc")
MEMORY_H = os.path.join(PLATFORM_DIR, "private", "memory.h")
MEMORY_INC = os.path.join(PLATFORM_DIR, "private", "memory.inc")
IRQ_H = os.path.join(PLATFORM_DIR, "private", "irq.h")
IRQ_INC = os.path.join(PLATFORM_DIR, "private", "irq.inc")

# --- tiny constant-expression evaluator (hex/dec, | & << >> + - ~ parens) ---

class _Parser:
    def __init__(self, text, env):
        self.text = text
        self.env = env
        self.pos = 0
        self.length = len(text)

    def _skip(self):
        while self.pos < self.length and self.text[self.pos].isspace():
            self.pos += 1

    def _peek(self):
        self._skip()
        if self.pos >= self.length:
            return ""
        for tok in ("<<", ">>"):
            if self.text.startswith(tok, self.pos):
                return tok
        return self.text[self.pos]

    def _accept(self, tok):
        self._skip()
        if self.text.startswith(tok, self.pos):
            self.pos += len(tok)
            return True
        return False

    def parse(self):
        value = self.parse_or()
        self._skip()
        if self.pos != self.length:
            raise ValueError("trailing tokens in %r" % self.text)
        return value

    def parse_or(self):
        value = self.parse_and()
        while self._accept("|"):
            value |= self.parse_and()
        return value

    def parse_and(self):
        value = self.parse_shift()
        while self._accept("&"):
            value &= self.parse_shift()
        return value

    def parse_shift(self):
        value = self.parse_add()
        while True:
            if self._accept("<<"):
                value = (value << self.parse_add()) & 0xFFFFFFFF
            elif self._accept(">>"):
                value >>= self.parse_add()
            else:
                return value

    def parse_add(self):
        value = self.parse_unary()
        while True:
            if self._accept("+"):
                value += self.parse_unary()
            elif self._accept("-"):
                value -= self.parse_unary()
            else:
                return value

    def parse_unary(self):
        if self._accept("~"):
            return ~self.parse_unary() & 0xFFFFFFFF
        if self._accept("-"):
            return -self.parse_unary()
        return self.parse_primary()

    def parse_primary(self):
        self._skip()
        match = re.match(r"(0[xX][0-9a-fA-F]+|\d+)[uUlL]*", self.text[self.pos:])
        if match:
            self.pos += len(match.group(0))
            return int(match.group(1), 0)
        match = re.match(r"[A-Za-z_]\w*", self.text[self.pos:])
        if match:
            name = match.group(0)
            self.pos += len(name)
            if name not in self.env:
                raise KeyError("undefined constant %s" % name)
            return evaluate(self.env[name], self.env)
        if self._accept("("):
            value = self.parse_or()
            if not self._accept(")"):
                raise ValueError("unbalanced parentheses")
            return value
        raise ValueError("unexpected token in %r at %d" % (self.text, self.pos))


def evaluate(text, env):
    text = str(text).strip()
    return _Parser(text, env).parse()


def _strip_comment(text, marker):
    index = text.find(marker)
    return text[:index] if index >= 0 else text


def parse_c_header(path):
    env = {}
    with open(path) as handle:
        # A `#define` may be continued with a backslash (the platform
        # headers compose mask values that way), so join continuations
        # before matching: the host tools read what the compiler reads.
        text = re.sub(r"\\\n", " ", handle.read())
    for line in text.splitlines():
        line = _strip_comment(line, "//").strip()
        match = re.match(r"#define\s+([A-Za-z_]\w*)\s+(.+)$", line)
        if match:
            env[match.group(1)] = _strip_comment(match.group(2),
                                                 "/*").strip()
    return env


def parse_asm_inc(path):
    env = {}
    with open(path) as handle:
        for line in handle:
            line = _strip_comment(line, ";").strip()
            match = re.match(r"([A-Za-z_]\w*)\s+=\s+(.+)$", line)
            if match:
                env[match.group(1)] = match.group(2).strip()
    return env
