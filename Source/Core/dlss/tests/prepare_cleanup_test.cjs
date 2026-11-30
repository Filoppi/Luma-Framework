// Compile the real destructor/Deinit text with CPU-only COM/NGX stand-ins.
const fs = require('node:fs');
const path = require('node:path');
const output = path.resolve(__dirname, '../../../../tmp/dlss-cleanup-tests');
fs.mkdirSync(output, { recursive: true });
const source = fs.readFileSync(path.join(__dirname, '../DLSS.cpp'), 'utf8');
function body(start) {
  const first = source.indexOf(start);
  if (first < 0) throw new Error('Missing extraction boundary: ' + start);
  const brace = source.indexOf('{', first);
  let level = 1, end = brace + 1;
  while (level && end < source.length) {
    if (source[end] === '{') ++level;
    if (source[end] === '}') --level;
    ++end;
  }
  if (level) throw new Error('Unbalanced extraction');
  return source.slice(first, end);
}
const internal = body('struct DLSSInternalInstance') + ';';
const first = source.indexOf('struct DLSSInstanceData');
const end = source.indexOf('// Based on "settings_data"', first);
if (first < 0 || end < 0) throw new Error('Data extraction boundary changed');
const data = source.slice(first, end) + '\n};';
const deinit = body('void NGX::DLSS::Deinit(');
if (!data.includes('NVSDK_NGX_D3D11_DestroyParameters') || !deinit.includes('device_lifetime'))
  throw new Error('Expected production cleanup absent');
fs.writeFileSync(path.join(output, 'production-cleanup.inc'),
  'namespace NGX {\n' + internal + '\n' + data + '\n}\n' + deinit + '\n');
console.log('Extracted unchanged production destructor and Deinit bodies; SDK/COM calls are test doubles only.');
