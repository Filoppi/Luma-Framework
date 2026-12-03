// Compile the production request reader with a saved-configuration stand-in.
const fs = require('node:fs');
const path = require('node:path');
const output = path.resolve(__dirname, '../../../../tmp/dlss-status-tests');
fs.mkdirSync(output, { recursive: true });
const source = fs.readFileSync(path.join(__dirname, '../main.cpp'), 'utf8');
const first = source.indexOf('static bool DlssRequestedByUser()');
if (first < 0) throw Error('Production request reader missing');
const brace = source.indexOf('{', first);
let level = 1, end = brace + 1;
while (level && end < source.length) {
  if (source[end] === '{') ++level;
  if (source[end] === '}') --level;
  ++end;
}
if (level) throw Error('Unbalanced production request reader');
fs.writeFileSync(path.join(output, 'production-status-request.inc'), source.slice(first, end) + '\n');
console.log('Extracted production saved-request reader; no graphics or NGX.');
