// Port of upstream src/renderer/relationUtils.test.ts and
// absoluteValueBars.test.ts against web/editor.js (GraphestEditor).
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import vm from 'node:vm';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..');
const source = readFileSync(path.join(root, 'web', 'editor.js'), 'utf8');
const sandbox = { window: {}, console };
vm.createContext(sandbox);
vm.runInContext(source, sandbox, { filename: 'editor.js' });
const GE = sandbox.window.GraphestEditor;
if (!GE) throw new Error('GraphestEditor not exported');

let failures = 0;
let checks = 0;
function eq(actual, expected, label) {
  checks += 1;
  const a = JSON.stringify(actual);
  const b = JSON.stringify(expected);
  if (a !== b) {
    failures += 1;
    console.error('FAIL ' + label + '\n  actual:   ' + a + '\n  expected: ' + b);
  }
}

function decorations(rel, cursor) {
  const tokens = Array.from(GE.tokenize(rel));
  return GE.getDecorations(tokens, GE.findAbsoluteValueBars(tokens), { start: cursor, end: cursor });
}
function bracketStarts(rel, cursor) {
  const dec = decorations(rel, cursor);
  return [...dec.highlightedLeftBrackets, ...dec.highlightedRightBrackets].map((t) => t.range.start);
}
function functionNames(rel, cursor) {
  return decorations(rel, cursor).highlightedFunctionNames.map((t) => t.source);
}
function absoluteValueBars(rel) {
  return GE.findAbsoluteValueBars(Array.from(GE.tokenize(rel))).map((pair) => [pair[0].range.start, pair[1].range.start]);
}

// --- relationUtils.test.ts: innermost brackets
eq(bracketStarts('|x| + (|y|)', 1), [0, 2], 'brackets |x| at 1');
eq(bracketStarts('|x| + (|y|)', 7), [6, 10], 'brackets (|y|) at 7');
eq(bracketStarts('|x| + (|y|)', 8), [7, 9], 'brackets |y| at 8');
eq(bracketStarts('|x| + (|y|)', 10), [6, 10], 'brackets ) at 10');
eq(bracketStarts('x = 1 || y = 1', 7), [], 'no brackets with ||');

// --- relationUtils.test.ts: function names with parentheses
eq(functionNames('sin(x)', 4), ['sin'], 'sin(x) at 4');
eq(functionNames('sin (x)', 5), ['sin'], 'sin (x) at 5');
eq(functionNames('sin()', 4), ['sin'], 'sin() at 4');
eq(functionNames('√(x)', 2), ['√'], '√(x) at 2');
eq(functionNames('√x', 2), [], '√x has no parentheses');
eq(functionNames('if(x > 0, x, 0)', 5), ['if'], 'if with 3 arguments');
eq(functionNames('if(x > 0, x)', 5), ['if'], 'if with 2 arguments');
eq(GE.FUNCTION_ARITIES.get('zeta'), [1, 2], 'zeta arity');
eq(GE.FUNCTION_ARITIES.get('ζ'), [1, 2], 'ζ arity');
eq(functionNames('ζ(x, 1/2)', 3), ['ζ'], 'Hurwitz ζ highlight');
eq(GE.altSymbolFor({ altKey: true, ctrlKey: false, metaKey: false, shiftKey: false, code: 'Digit2' }), '√', 'Alt+2 inserts √');
eq(functionNames('sin(|x|)', 5), [], 'sin(|x|) not a function application');
eq(functionNames('sin(x, y)', 4), [], 'sin(x, y) wrong arity');
eq(functionNames('x(x − 1)', 2), [], 'x(..) not a function');
eq(functionNames('γ(x)', 2), [], 'gamma(x) wrong arity');
eq(functionNames('γ(x, y)', 2), ['γ'], 'gamma(x, y)');
eq(functionNames('max(x, y, 1)', 4), ['max'], 'max variadic');
eq(functionNames('atan2(y, max(x, 1))', 6), ['atan2'], 'nested atan2');

// --- relationUtils.ts: implicit multiplication is a space between two numbers
function multStarts(rel) {
  const tokens = Array.from(GE.tokenize(rel));
  return GE.getDecorations(tokens, GE.findAbsoluteValueBars(tokens), null).multiplications.map((t) => t.range.start);
}
eq(multStarts('1 2'), [1], 'space between numbers');
eq(multStarts('2x'), [], 'number then identifier is not decorated');
eq(multStarts('x 2'), [], 'identifier then number is not decorated');

// --- relationUtils.test.ts: tokenize
const kinds = {
  Identifier: GE.TokenKind.Identifier,
  Space: GE.TokenKind.Space,
  Equals: GE.TokenKind.Equals,
  LParen: GE.TokenKind.LParen,
  RParen: GE.TokenKind.RParen,
};
const expected = [
  [kinds.Identifier, 0, 1, 'y'],
  [kinds.Space, 1, 2, ' '],
  [kinds.Equals, 2, 3, '='],
  [kinds.Space, 3, 4, ' '],
  [kinds.Identifier, 4, 7, 'sin'],
  [kinds.LParen, 7, 8, '('],
  [kinds.Identifier, 8, 9, 'x'],
  [kinds.RParen, 9, 10, ')'],
];
eq(
  Array.from(GE.tokenize('y = sin(x)')).map((t) => [t.kind, t.range.start, t.range.end, t.source]),
  expected,
  'tokenize y = sin(x)',
);

// --- absoluteValueBars.test.ts: generated cases
const cases = readFileSync(path.join(root, 'upstream', 'graphest-33a261e9', 'src', 'renderer', 'absoluteValueBars.jsonl'), 'utf8')
  .trimEnd()
  .split('\n')
  .map((line) => JSON.parse(line));
for (const [rel, bars] of cases) eq(absoluteValueBars(rel), bars, 'bars ' + rel);
eq(absoluteValueBars('y = |x'), [], 'invalid unclosed bar');
eq(absoluteValueBars('y = |x| + '), [[4, 6]], 'trailing plus');
eq(absoluteValueBars('y = |x| + |'), [[4, 6]], 'trailing bar');
eq(absoluteValueBars('y = |x + |y|'), [[9, 11]], 'nested bars');
const longRel = Array.from({ length: 5000 }, () => '|x| = 1').join(' || ');
try {
  absoluteValueBars(longRel);
  checks += 1;
} catch (err) {
  failures += 1;
  console.error('FAIL long relation threw: ' + err);
}

// --- normalize.ts / functions.ts sanity
eq(GE.normalizeRelation('sin^-1(x)'), 'sin^−1(x)', 'normalize hyphen-minus');
eq(GE.normalizeRelation('asin(x)'), 'sin⁻¹(x)', 'normalize asin');
eq(GE.normalizeRelation('ln(x)'), 'log(x)', 'normalize ln');
eq(GE.normalizeRelation('\u00a0x'), ' x', 'normalize nbsp');
eq(GE.normalizeRelation('x <= 1'), 'x ≤ 1', 'normalize <=');
eq(GE.normalizeRelation('y = asin(ln(x))'), 'y = sin⁻¹(log(x))', 'normalize aliases in one pass');
eq(GE.normalizeRelation('acos(erfinv(x))'), 'cos⁻¹(erf⁻¹(x))', 'normalize inverse aliases');
eq(GE.normalizeRelation('lnGamma(x)'), 'logGamma(x)', 'normalize lnGamma');
{
  const once = GE.normalizeRelation('y = atanh(ln(x)) + acos(x)');
  eq(GE.normalizeRelation(once), once, 'normalization is stable');
}
eq(GE.FUNCTION_ARITIES.get('sin'), [1, 1], 'sin arity');
eq(GE.FUNCTION_ARITIES.get('atan2'), [2, 2], 'atan2 arity');
eq(GE.FUNCTION_ARITIES.get('max'), [2, Infinity], 'max variadic arity');
eq(GE.SYMBOLS.length, 19, 'symbol palette size');

if (failures > 0) {
  console.error(failures + '/' + checks + ' checks failed');
  process.exit(1);
}
console.log('test_editor_js: ' + checks + ' checks passed');
