/* Graphest Web — relation input tokenizer, decorations, normalization and
   symbol insertion. Port of upstream src/renderer/relationUtils.ts,
   absoluteValueBars.ts, functions.ts and src/common/normalize.ts. */
(function (global) {
  'use strict';

  const TokenKind = {
    And: 1, Asterisk: 2, Bar: 3, Caret: 4, Comma: 5, DoubleCarets: 6,
    Equals: 7, GreaterThan: 8, GreaterThanOrEquals: 9, Identifier: 10,
    LBracket: 11, LCeil: 12, LessThan: 13, LessThanOrEquals: 14, LFloor: 15,
    LParen: 16, Minus: 17, Not: 18, Number: 19, Or: 20, Plus: 21,
    RBracket: 22, RCeil: 23, RFloor: 24, RParen: 25, Slash: 26, Space: 27,
    Tilde: 28, Unknown: 29,
  };

  class Token {
    constructor(kind, start, end, source) {
      this.kind = kind;
      this.range = { start: start, end: end };
      this.source = source;
    }
    isLeftBracket() {
      return this.kind === TokenKind.LBracket || this.kind === TokenKind.LCeil ||
        this.kind === TokenKind.LFloor || this.kind === TokenKind.LParen;
    }
    isRightBracket() {
      return this.kind === TokenKind.RBracket || this.kind === TokenKind.RCeil ||
        this.kind === TokenKind.RFloor || this.kind === TokenKind.RParen;
    }
    isMatchingLeftBracketWith(right) {
      return (this.kind === TokenKind.LBracket && right.kind === TokenKind.RBracket) ||
        (this.kind === TokenKind.LCeil && right.kind === TokenKind.RCeil) ||
        (this.kind === TokenKind.LFloor && right.kind === TokenKind.RFloor) ||
        (this.kind === TokenKind.LParen && right.kind === TokenKind.RParen);
    }
  }

  const LEFT_BRACKET_TO_RIGHT = new Map([['(', ')'], ['[', ']'], ['⌈', '⌉'], ['⌊', '⌋']]);
  const RIGHT_BRACKET_TO_LEFT = new Map([[')', '('], [']', '['], ['⌉', '⌈'], ['⌋', '⌊']]);

  function areBracketsBalanced(tokens) {
    const stack = [];
    for (const token of tokens) {
      if (token.isLeftBracket()) {
        stack.push(token);
      } else if (token.isRightBracket()) {
        const left = stack.pop();
        if (!left || !left.isMatchingLeftBracketWith(token)) return false;
      }
    }
    return stack.length === 0;
  }

  const EXPECTED_AFTER_LEFT_BRACKET = new Set([
    TokenKind.Bar, TokenKind.Identifier, TokenKind.LBracket, TokenKind.LCeil,
    TokenKind.LFloor, TokenKind.LParen, TokenKind.Minus, TokenKind.Not,
    TokenKind.Number, TokenKind.Plus, TokenKind.RBracket, TokenKind.RCeil,
    TokenKind.RFloor, TokenKind.RParen, TokenKind.Space, TokenKind.Tilde,
  ]);
  const EXPECTED_BEFORE_RIGHT_BRACKET = new Set([
    TokenKind.Bar, TokenKind.Identifier, TokenKind.LBracket, TokenKind.LCeil,
    TokenKind.LFloor, TokenKind.LParen, TokenKind.Number, TokenKind.RBracket,
    TokenKind.RCeil, TokenKind.RFloor, TokenKind.RParen, TokenKind.Space,
  ]);

  const IDENTIFIER = /^(?:√|\p{Alphabetic}[\p{Alphabetic}\p{N}'⁻]*)/u;
  const NUMBER_LITERAL = /^(?:\d+\.?\d*|\.\d+)/;

  function* tokenize(rel) {
    let i = 0;
    while (i < rel.length) {
      let kind;
      switch (rel.slice(i, i + 2)) {
        case '&&': kind = TokenKind.And; break;
        case '^^': kind = TokenKind.DoubleCarets; break;
        case '>=': kind = TokenKind.GreaterThanOrEquals; break;
        case '<=': kind = TokenKind.LessThanOrEquals; break;
      }
      if (kind !== undefined) {
        yield new Token(kind, i, i + 2, rel.slice(i, i + 2));
        i += 2;
        continue;
      }
      switch (rel[i]) {
        case ' ': case '\t': kind = TokenKind.Space; break;
        case '∧': kind = TokenKind.And; break;
        case '*': kind = TokenKind.Asterisk; break;
        case '|': kind = TokenKind.Bar; break;
        case '^': kind = TokenKind.Caret; break;
        case ',': kind = TokenKind.Comma; break;
        case '=': kind = TokenKind.Equals; break;
        case '>': kind = TokenKind.GreaterThan; break;
        case '≥': kind = TokenKind.GreaterThanOrEquals; break;
        case '[': kind = TokenKind.LBracket; break;
        case '⌈': kind = TokenKind.LCeil; break;
        case '<': kind = TokenKind.LessThan; break;
        case '≤': kind = TokenKind.LessThanOrEquals; break;
        case '⌊': kind = TokenKind.LFloor; break;
        case '(': kind = TokenKind.LParen; break;
        case '-': case '−': kind = TokenKind.Minus; break;
        case '!': case '¬': kind = TokenKind.Not; break;
        case '∨': kind = TokenKind.Or; break;
        case '+': kind = TokenKind.Plus; break;
        case ']': kind = TokenKind.RBracket; break;
        case '⌉': kind = TokenKind.RCeil; break;
        case '⌋': kind = TokenKind.RFloor; break;
        case ')': kind = TokenKind.RParen; break;
        case '/': kind = TokenKind.Slash; break;
        case '~': kind = TokenKind.Tilde; break;
      }
      if (kind !== undefined) {
        yield new Token(kind, i, i + 1, rel[i]);
        i++;
        continue;
      }
      const forward = rel.slice(i);
      const identifier = forward.match(IDENTIFIER);
      if (identifier) {
        const len = identifier[0].length;
        yield new Token(TokenKind.Identifier, i, i + len, identifier[0]);
        i += len;
        continue;
      }
      const numberLiteral = forward.match(NUMBER_LITERAL);
      if (numberLiteral) {
        const len = numberLiteral[0].length;
        yield new Token(TokenKind.Number, i, i + len, numberLiteral[0]);
        i += len;
        continue;
      }
      yield new Token(TokenKind.Unknown, i, i + 1, rel.slice(i, i + 1));
      i++;
    }
  }

  /* ---- function arities (src/renderer/functions.ts) ---- */
  const FUNCTION_ARITIES = new Map([
    ['Ai', [1, 1]], ["Ai'", [1, 1]], ['Beta', [2, 3]], ['Bi', [1, 1]],
    ["Bi'", [1, 1]], ['C', [1, 1]], ['Chi', [1, 1]], ['Ci', [1, 1]],
    ['E', [1, 2]], ['Ei', [1, 1]], ['En', [2, 2]], ['F', [2, 2]],
    ['Gamma', [1, 2]], ['I', [2, 3]], ['Im', [1, 1]], ['I⁻¹', [3, 3]],
    ['J', [2, 2]], ['K', [1, 2]], ['Li', [2, 2]], ['P', [2, 2]],
    ['Pi', [2, 3]], ['P⁻¹', [2, 2]], ['Q', [2, 2]], ['Q⁻¹', [2, 2]],
    ['Re', [1, 1]], ['S', [1, 1]], ['Shi', [1, 1]], ['Si', [1, 1]],
    ['W', [1, 2]], ['Y', [2, 2]], ['abs', [1, 1]], ['arg', [1, 1]],
    ['atan2', [2, 2]], ['cd', [2, 2]], ['ceil', [1, 1]], ['cn', [2, 2]],
    ['cos', [1, 1]], ['cosh', [1, 1]], ['cosh⁻¹', [1, 1]], ['cos⁻¹', [1, 1]],
    ['cot', [1, 1]], ['coth', [1, 1]], ['coth⁻¹', [1, 1]], ['cot⁻¹', [1, 1]],
    ['cs', [2, 2]], ['csc', [1, 1]], ['csch', [1, 1]], ['csch⁻¹', [1, 1]],
    ['csc⁻¹', [1, 1]], ['dc', [2, 2]], ['dn', [2, 2]], ['ds', [2, 2]],
    ['erf', [1, 1]], ['erfc', [1, 1]], ['erfc⁻¹', [1, 1]], ['erfi', [1, 1]],
    ['erf⁻¹', [1, 1]], ['exp', [1, 1]], ['floor', [1, 1]], ['gamma', [2, 2]],
    ['gcd', [2, Infinity]], ['if', [2, Infinity]], ['largest', [2, 2]],
    ['lcm', [2, Infinity]], ['li', [1, 1]], ['log', [1, 2]],
    ['logGamma', [1, 1]], ['logΓ', [1, 1]], ['max', [2, Infinity]],
    ['min', [2, Infinity]], ['mod', [2, 2]], ['nc', [2, 2]], ['nd', [2, 2]],
    ['ns', [2, 2]], ['psi', [1, 2]], ['root', [2, 2]], ['sc', [2, 2]],
    ['sd', [2, 2]], ['sec', [1, 1]], ['sech', [1, 1]], ['sech⁻¹', [1, 1]],
    ['sec⁻¹', [1, 1]], ['sgn', [1, 1]], ['sin', [1, 1]], ['sinc', [1, 1]],
    ['sinh', [1, 1]], ['sinh⁻¹', [1, 1]], ['sin⁻¹', [1, 1]], ['smallest', [2, 2]],
    ['sn', [2, 2]], ['sqrt', [1, 1]], ['tan', [1, 1]], ['tanh', [1, 1]],
    ['tanh⁻¹', [1, 1]], ['tan⁻¹', [1, 1]], ['zeta', [1, 2]], ['Β', [2, 3]],
    ['Γ', [1, 2]], ['Π', [2, 3]], ['γ', [2, 2]], ['ζ', [1, 2]], ['ψ', [1, 2]],
    ['√', [1, 1]],
  ]);

  function isFunctionApplication(name, argumentCount) {
    const arities = FUNCTION_ARITIES.get(name);
    if (arities === undefined) return false;
    return arities[0] <= argumentCount && argumentCount <= arities[1];
  }

  function getFunctionName(tokens, left, right) {
    if (left.kind !== TokenKind.LParen) return undefined;
    const leftIndex = tokens.indexOf(left);
    let i = leftIndex - 1;
    while (tokens[i] && tokens[i].kind === TokenKind.Space) i--;
    const name = tokens[i];
    if (!name || name.kind !== TokenKind.Identifier) return undefined;
    let argumentCount = 1;
    let depth = 0;
    const rightIndex = tokens.indexOf(right);
    for (const token of tokens.slice(leftIndex + 1, rightIndex)) {
      if (token.isLeftBracket()) depth++;
      else if (token.isRightBracket()) depth--;
      else if (depth === 0 && token.kind === TokenKind.Comma) argumentCount++;
    }
    return isFunctionApplication(name.source, argumentCount) ? name : undefined;
  }

  /* ---- absolute value bars (src/renderer/absoluteValueBars.ts) ---- */
  const ERROR = 'error';
  const FAILURE = 'failure';
  function isParsed(r) { return typeof r === 'object' && r !== null; }
  function cut(r) { return r === ERROR ? FAILURE : r; }
  function withIsBoolean(r, isBoolean) {
    return isParsed(r) ? { end: r.end, isBoolean: isBoolean } : r;
  }
  const BOOLEAN_OPERATORS = [
    TokenKind.And, TokenKind.Equals, TokenKind.GreaterThan,
    TokenKind.GreaterThanOrEquals, TokenKind.LessThan, TokenKind.LessThanOrEquals,
    TokenKind.Or,
  ];
  const BINARY_OPERATORS = BOOLEAN_OPERATORS.concat([
    TokenKind.Asterisk, TokenKind.Minus, TokenKind.Plus, TokenKind.Slash,
  ]);

  class AbsoluteValueBarFinder {
    constructor(tokens) {
      this.tokens = tokens;
      this.pairs = [];
      this.memo = new Map();
    }
    parse() {
      const end = this.tokens.length;
      this.expr(this.space0(0, end), end);
    }
    kind(i, end) { return i < end ? this.tokens[i].kind : undefined; }
    nextBar(i, end) {
      while (i < end && this.tokens[i].kind !== TokenKind.Bar) i++;
      return i;
    }
    space0(i, end) {
      while (this.kind(i, end) === TokenKind.Space) i++;
      return i;
    }
    contentBarrier(i, end) {
      let depth = 0;
      for (; i < end; i++) {
        const token = this.tokens[i];
        if (token.isLeftBracket()) depth++;
        else if (token.isRightBracket()) {
          depth--;
          if (depth < 0) return i;
        } else if (depth === 0 && BOOLEAN_OPERATORS.indexOf(token.kind) >= 0) {
          return i;
        }
      }
      return end;
    }
    exprWithinBarsTerminatedWithSpace0(i, end) {
      const barrier = this.contentBarrier(i, end);
      let barIndex = this.nextBar(i, end);
      let evenBarsTaken = true;
      while (barIndex <= barrier) {
        if (evenBarsTaken) {
          const n = this.pairs.length;
          const x = this.expr(i, barIndex);
          if (isParsed(x) && !x.isBoolean && this.space0(x.end, barIndex) === barIndex) {
            return { end: barIndex, isBoolean: false };
          }
          this.pairs.length = n;
        }
        if (barIndex === end) break;
        barIndex = this.nextBar(barIndex + 1, end);
        evenBarsTaken = !evenBarsTaken;
      }
      return this.expr(i, end);
    }
    absoluteValue(i, end) {
      let x;
      if (this.kind(i + 1, end) !== TokenKind.Bar) {
        x = cut(this.exprWithinBarsTerminatedWithSpace0(this.space0(i + 1, end), end));
      } else {
        const n = this.pairs.length;
        x = this.exprWithinBarsTerminatedWithSpace0(i + 1, end);
        if (!isParsed(x)) { this.pairs.length = n; return ERROR; }
      }
      if (!isParsed(x)) return x;
      if (this.kind(x.end, end) !== TokenKind.Bar) return FAILURE;
      this.pairs.push([i, x.end]);
      return { end: x.end + 1, isBoolean: false };
    }
    bracketed(i, end) {
      const left = this.tokens[i];
      let x = cut(this.expr(this.space0(i + 1, end), end));
      while (isParsed(x)) {
        const j = this.space0(x.end, end);
        if (this.kind(j, end) === TokenKind.Comma) {
          x = cut(this.expr(this.space0(j + 1, end), end));
        } else if (j < end && left.isMatchingLeftBracketWith(this.tokens[j])) {
          return { end: j + 1, isBoolean: left.kind === TokenKind.LParen && x.isBoolean };
        } else {
          return FAILURE;
        }
      }
      return x;
    }
    primaryExpr(i, end) {
      switch (this.kind(i, end)) {
        case undefined: return ERROR;
        case TokenKind.Bar: return this.absoluteValue(i, end);
        case TokenKind.Identifier: {
          const name = this.tokens[i].source;
          return { end: i + 1, isBoolean: name === 'false' || name === 'true' };
        }
        case TokenKind.Number: return { end: i + 1, isBoolean: false };
        default:
          return this.tokens[i].isLeftBracket() ? this.bracketed(i, end) : ERROR;
      }
    }
    powerExpr(i, end) {
      const x = this.primaryExpr(i, end);
      if (!isParsed(x)) return x;
      const j = this.space0(x.end, end);
      const kind = this.kind(j, end);
      if (kind !== TokenKind.Caret && kind !== TokenKind.DoubleCarets) return x;
      return withIsBoolean(cut(this.unaryExpr(this.space0(j + 1, end), end)), false);
    }
    unaryExpr(i, end) {
      const kind = this.kind(i, end);
      if (kind !== TokenKind.Minus && kind !== TokenKind.Not &&
          kind !== TokenKind.Plus && kind !== TokenKind.Tilde) {
        return this.powerExpr(i, end);
      }
      const x = cut(this.unaryExpr(this.space0(i + 1, end), end));
      return withIsBoolean(x, kind === TokenKind.Not ||
        (kind === TokenKind.Plus && isParsed(x) && x.isBoolean));
    }
    binaryExpr(i, end) {
      let x = this.unaryExpr(i, end);
      let hasBooleanOperator = false;
      while (isParsed(x)) {
        const j = this.space0(x.end, end);
        const kind = this.kind(j, end);
        let y;
        if (kind !== undefined && BINARY_OPERATORS.indexOf(kind) >= 0) {
          hasBooleanOperator = hasBooleanOperator || BOOLEAN_OPERATORS.indexOf(kind) >= 0;
          y = cut(this.unaryExpr(this.space0(j + 1, end), end));
        } else {
          const n = this.pairs.length;
          y = this.powerExpr(j, end);
          if (y === ERROR) {
            this.pairs.length = n;
            if (kind !== TokenKind.Bar || this.kind(j + 1, end) !== TokenKind.Bar) break;
            hasBooleanOperator = true;
            y = cut(this.unaryExpr(this.space0(j + 2, end), end));
          }
        }
        x = withIsBoolean(y, hasBooleanOperator);
      }
      return x;
    }
    expr(i, end) {
      const key = i * (this.tokens.length + 1) + end;
      const memo = this.memo.get(key);
      if (memo) {
        for (const pair of memo.pairs) this.pairs.push(pair);
        return memo.result;
      }
      const n = this.pairs.length;
      const result = this.binaryExpr(i, end);
      this.memo.set(key, { pairs: this.pairs.slice(n), result: result });
      return result;
    }
  }

  function findAbsoluteValueBars(tokens) {
    const finder = new AbsoluteValueBarFinder(tokens);
    try {
      finder.parse();
    } catch (e) {
      if (e instanceof RangeError) return [];
      throw e;
    }
    return finder.pairs.slice().sort(function (a, b) { return a[0] - b[0]; })
      .map(function (pair) { return [tokens[pair[0]], tokens[pair[1]]]; });
  }

  /* ---- decorations (src/renderer/relationUtils.ts) ---- */
  function getDecorations(tokens, absoluteValueBars, selection) {
    let highlightedBrackets;
    const multiplications = [];
    const syntaxErrors = [];
    const leftBrackets = [];
    const encloses = function (pair) {
      return selection !== null && pair[0].range.start < selection.start &&
        selection.end <= pair[1].range.start;
    };
    {
      const next = tokens[0];
      if (next && !EXPECTED_AFTER_LEFT_BRACKET.has(next.kind)) syntaxErrors.push(next);
    }
    for (let i = 0; i < tokens.length; i++) {
      const token = tokens[i];
      const prev = tokens[i - 1];
      const next = tokens[i + 1];
      if (token.isLeftBracket()) {
        leftBrackets.push(token);
        if (next && !EXPECTED_AFTER_LEFT_BRACKET.has(next.kind)) syntaxErrors.push(next);
      } else if (token.isRightBracket()) {
        const left = leftBrackets.pop();
        if (!left || !left.isMatchingLeftBracketWith(token)) {
          for (const t of leftBrackets) syntaxErrors.push(t);
          if (left) syntaxErrors.push(left);
          syntaxErrors.push(token);
          leftBrackets.length = 0;
        } else if (!highlightedBrackets && encloses([left, token])) {
          highlightedBrackets = [left, token];
        }
        if (prev && !EXPECTED_BEFORE_RIGHT_BRACKET.has(prev.kind)) syntaxErrors.push(prev);
      } else if (token.kind === TokenKind.Space) {
        if (prev && prev.kind === TokenKind.Number && next && next.kind === TokenKind.Number) {
          multiplications.push(token);
        }
      } else if (token.kind === TokenKind.Unknown) {
        syntaxErrors.push(token);
      }
    }
    for (const t of leftBrackets) syntaxErrors.push(t);
    {
      const prev = tokens[tokens.length - 1];
      if (prev && !EXPECTED_BEFORE_RIGHT_BRACKET.has(prev.kind)) syntaxErrors.push(prev);
    }
    for (const bars of absoluteValueBars) {
      if (encloses(bars) &&
          (!highlightedBrackets || bars[0].range.start > highlightedBrackets[0].range.start)) {
        highlightedBrackets = bars;
      }
    }
    const functionName = highlightedBrackets
      ? getFunctionName(tokens, highlightedBrackets[0], highlightedBrackets[1])
      : undefined;
    return {
      highlightedFunctionNames: functionName ? [functionName] : [],
      highlightedLeftBrackets: highlightedBrackets ? [highlightedBrackets[0]] : [],
      highlightedRightBrackets: highlightedBrackets ? [highlightedBrackets[1]] : [],
      multiplications: multiplications,
      syntaxErrors: syntaxErrors,
    };
  }

  /* ---- normalization (src/common/normalize.ts) ---- */
  function functionName(name) {
    return new RegExp('(?<!\\p{Alphabetic}[\\p{Alphabetic}\\p{N}\'⁻]*)' + name + '(?=\\s*\\()', 'gu');
  }
  const NORMALIZATION_RULES = [
    [/-/g, '−'],
    [/<=/g, '≤'],
    [/>=/g, '≥'],
    [/\u00a0/g, ' '],
    [/\t/g, '    '],
    [/\r\n/g, ' '],
    [/\r/g, ' '],
    [/\n/g, ' '],
    [functionName('acos'), 'cos⁻¹'],
    [functionName('acosh'), 'cosh⁻¹'],
    [functionName('acot'), 'cot⁻¹'],
    [functionName('acoth'), 'coth⁻¹'],
    [functionName('acsc'), 'csc⁻¹'],
    [functionName('acsch'), 'csch⁻¹'],
    [functionName('asec'), 'sec⁻¹'],
    [functionName('asech'), 'sech⁻¹'],
    [functionName('asin'), 'sin⁻¹'],
    [functionName('asinh'), 'sinh⁻¹'],
    [functionName('atan'), 'tan⁻¹'],
    [functionName('atanh'), 'tanh⁻¹'],
    [functionName('erfcinv'), 'erfc⁻¹'],
    [functionName('erfinv'), 'erf⁻¹'],
    [functionName('ln'), 'log'],
    [functionName('lnGamma'), 'logGamma'],
    [functionName('lnΓ'), 'logΓ'],
    [functionName('rankedMax'), 'largest'],
    [functionName('rankedMin'), 'smallest'],
  ];
  function normalizeRelation(rel) {
    // Upstream repeats each rule until it stops matching (normalize.ts:39-45),
    // so a rule whose replacement can feed a later one still settles. The guard
    // only protects against a rule that maps text onto itself.
    for (const rule of NORMALIZATION_RULES) {
      const pat = rule[0];
      for (let guard = 0; guard < 64 && pat.test(rel); guard++) {
        pat.lastIndex = 0;
        rel = rel.replace(pat, rule[1]);
      }
      pat.lastIndex = 0;
    }
    return rel;
  }

  /* ---- decorated input ---- */
  function attachRelationEditor(input, opts) {
    opts = opts || {};
    const wrap = document.createElement('span');
    wrap.className = 'rel-editor';
    const pre = document.createElement('pre');
    pre.className = 'rel-editor-deco';
    pre.setAttribute('aria-hidden', 'true');
    if (input.parentNode) input.parentNode.insertBefore(wrap, input);
    wrap.appendChild(pre);
    wrap.appendChild(input);
    input.classList.add('rel-editor-input');

    let lastText = null;
    function selection() {
      if (document.activeElement !== input) return null;
      const s = input.selectionStart, e = input.selectionEnd;
      if (typeof s !== 'number' || typeof e !== 'number') return null;
      return { start: s, end: e };
    }
    function render() {
      const text = input.value;
      const tokens = Array.from(tokenize(text));
      const bars = findAbsoluteValueBars(tokens);
      const dec = getDecorations(tokens, bars, selection());
      const classes = new Array(text.length).fill('');
      const mark = function (tok, cls) {
        if (!tok) return;
        for (let i = tok.range.start; i < tok.range.end && i < classes.length; i++) {
          classes[i] += (classes[i] ? ' ' : '') + cls;
        }
      };
      for (const t of dec.highlightedFunctionNames) mark(t, 'd-fn');
      for (const t of dec.highlightedLeftBrackets) mark(t, 'd-lb');
      for (const t of dec.highlightedRightBrackets) mark(t, 'd-rb');
      for (const t of dec.multiplications) mark(t, 'd-mul');
      for (const t of dec.syntaxErrors) mark(t, 'd-syn');
      const err = opts.getError ? opts.getError() : null;
      if (err && typeof err.start === 'number' && typeof err.end === 'number' && err.end > err.start) {
        const lead = text.length - text.replace(/^\s+/, '').length;
        const s = Math.max(0, Math.min(classes.length, err.start + lead));
        const e = Math.max(s, Math.min(classes.length, err.end + lead));
        for (let i = s; i < e; i++) classes[i] += (classes[i] ? ' ' : '') + 'd-verr';
      }
      pre.textContent = '';
      let i = 0;
      while (i < text.length) {
        let j = i + 1;
        while (j < text.length && classes[j] === classes[i]) j++;
        const chunk = text.slice(i, j);
        if (classes[i]) {
          const span = document.createElement('span');
          span.className = classes[i];
          span.textContent = chunk;
          pre.appendChild(span);
        } else {
          pre.appendChild(document.createTextNode(chunk));
        }
        i = j;
      }
      if (text !== lastText) { lastText = text; }
      pre.scrollLeft = input.scrollLeft;
    }
    function sync() { render(); }
    input.addEventListener('input', render);
    input.addEventListener('scroll', function () { pre.scrollLeft = input.scrollLeft; });
    input.addEventListener('keyup', render);
    input.addEventListener('mouseup', render);
    input.addEventListener('focus', render);
    input.addEventListener('blur', render);
    input.addEventListener('select', render);
    document.addEventListener('selectionchange', function () {
      if (document.activeElement === input) render();
    });
    render();
    return { sync: sync, render: render, pre: pre };
  }

  function insertTextAtSelection(input, text, opts) {
    opts = opts || {};
    const value = input.value;
    const s = typeof input.selectionStart === 'number' ? input.selectionStart : value.length;
    const e = typeof input.selectionEnd === 'number' ? input.selectionEnd : value.length;
    input.value = value.slice(0, s) + text + value.slice(e);
    const caret = s + text.length;
    if (opts.select !== false) {
      try { input.setSelectionRange(caret, caret); } catch (err) { /* not focusable */ }
    }
    input.dispatchEvent(new Event('input', { bubbles: true }));
  }

  function insertPairAtSelection(input, left, right) {
    const value = input.value;
    const s = typeof input.selectionStart === 'number' ? input.selectionStart : value.length;
    const e = typeof input.selectionEnd === 'number' ? input.selectionEnd : value.length;
    input.value = value.slice(0, s) + left + value.slice(s, e) + right + value.slice(e);
    const caret = s + left.length;
    try { input.setSelectionRange(caret, caret + (e - s)); } catch (err) { /* not focusable */ }
    input.dispatchEvent(new Event('input', { bubbles: true }));
  }

  /* ---- Alt symbol shortcuts (RelationInput.tsx:544-554,600-660) ---- */
  // Alt+letter inserts the Greek letter, Shift+Alt the capital, and a few
  // punctuation codes insert maths symbols. Keyed by e.code so the mapping does
  // not depend on the keyboard layout.
  const ALT_SYMBOLS = {
    KeyA: 'α', KeyB: 'β', KeyC: 'χ', KeyD: 'δ', KeyE: 'ε', KeyF: 'φ', KeyG: 'γ',
    KeyH: 'η', KeyI: 'ι', KeyK: 'κ', KeyL: 'λ', KeyM: 'μ', KeyN: 'ν', KeyO: 'ο',
    KeyP: 'π', KeyQ: 'θ', KeyR: 'ρ', KeyS: 'σ', KeyT: 'τ', KeyU: 'υ', KeyW: 'ω',
    KeyX: 'ξ', KeyY: 'ψ', KeyZ: 'ζ', Minus: '⁻¹', Comma: '≤', Period: '≥',
    Digit1: '¬', Digit2: '√', Digit7: '∧', Backslash: '∨', BracketLeft: '⌊', BracketRight: '⌋',
  };
  const SHIFT_ALT_SYMBOLS = {
    KeyA: 'Α', KeyB: 'Β', KeyC: 'Χ', KeyD: 'Δ', KeyE: 'Ε', KeyF: 'Φ', KeyG: 'Γ',
    KeyH: 'Η', KeyI: 'Ι', KeyK: 'Κ', KeyL: 'Λ', KeyM: 'Μ', KeyN: 'Ν', KeyO: 'Ο',
    KeyP: 'Π', KeyQ: 'Θ', KeyR: 'Ρ', KeyS: 'Σ', KeyT: 'Τ', KeyU: 'Υ', KeyW: 'Ω',
    KeyX: 'Ξ', KeyY: 'Ψ', KeyZ: 'Ζ', BracketLeft: '⌈', BracketRight: '⌉',
  };

  function altSymbolFor(e) {
    if (!e || !e.altKey || e.ctrlKey || e.metaKey) return null;
    const table = e.shiftKey ? SHIFT_ALT_SYMBOLS : ALT_SYMBOLS;
    return table[e.code] || null;
  }

  // Inserts the symbol for an Alt key event; returns false when the event is not
  // one of the shortcuts, so the caller can leave the default action alone.
  function handleAltShortcut(input, e) {
    const symbol = altSymbolFor(e);
    if (!symbol) return false;
    insertTextAtSelection(input, symbol);
    return true;
  }

  const SYMBOLS = [
    { label: 'π', title: 'pi', text: 'π' },
    { label: 'θ', title: 'theta', text: 'θ' },
    { label: 'i', title: 'imaginary unit', text: 'i' },
    { label: 'e', title: 'Euler number', text: 'e' },
    { label: 'γ', title: 'gamma', text: 'γ' },
    { label: '²', title: 'squared', text: '²' },
    { label: '³', title: 'cubed', text: '³' },
    { label: '⁻¹', title: 'inverse', text: '⁻¹' },
    { label: '√', title: 'square root', text: '√' },
    { label: '∞', title: 'infinity', text: '∞' },
    { label: '≤', title: 'less than or equal', text: '≤' },
    { label: '≥', title: 'greater than or equal', text: '≥' },
    { label: '≠', title: 'not equal', text: '≠' },
    { label: '∧', title: 'logical AND', text: '∧' },
    { label: '∨', title: 'logical OR', text: '∨' },
    { label: '¬', title: 'logical NOT', text: '¬' },
    { label: '| |', title: 'absolute value', left: '|', right: '|' },
    { label: '⌊ ⌋', title: 'floor', left: '⌊', right: '⌋' },
    { label: '⌈ ⌉', title: 'ceiling', left: '⌈', right: '⌉' },
  ];

  global.GraphestEditor = {
    TokenKind: TokenKind,
    Token: Token,
    tokenize: tokenize,
    areBracketsBalanced: areBracketsBalanced,
    getDecorations: getDecorations,
    findAbsoluteValueBars: findAbsoluteValueBars,
    isFunctionApplication: isFunctionApplication,
    normalizeRelation: normalizeRelation,
    NORMALIZATION_RULES: NORMALIZATION_RULES,
    FUNCTION_ARITIES: FUNCTION_ARITIES,
    attachRelationEditor: attachRelationEditor,
    insertTextAtSelection: insertTextAtSelection,
    insertPairAtSelection: insertPairAtSelection,
    ALT_SYMBOLS: ALT_SYMBOLS,
    SHIFT_ALT_SYMBOLS: SHIFT_ALT_SYMBOLS,
    altSymbolFor: altSymbolFor,
    handleAltShortcut: handleAltShortcut,
    SYMBOLS: SYMBOLS,
  };
})(typeof window !== 'undefined' ? window : this);
