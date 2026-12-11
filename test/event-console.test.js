const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const source = fs.readFileSync(path.join(__dirname, '..', 'src', 'EventLogger.cpp'), 'utf8');
const start = source.indexOf('function appendRow(');
const end = source.indexOf('function clearLog()', start);
assert(start >= 0 && end > start, 'Event console functions not found');

const rows = [];
const context = {
  document: {
    createElement: () => ({
      dataset: {},
      children: [],
      appendChild(child) { this.children.push(child); }
    }),
    body: { scrollHeight: 100 }
  },
  window: { scrollTo() {} },
  logBody: { appendChild(row) { rows.push(row); } },
  isNearBottom: () => false,
  autoFollow: false,
  visibleStatuses: new Set(['OK', 'ERROR']),
  selectedTag: '',
  addTagOption() {}
};

vm.createContext(context);
vm.runInContext(source.slice(start, end), context);
const cells = row => row.children.map(cell => cell.textContent);

context.parseAndAddLine('#1 [00:00:00] [OK   ] Starting');
assert.deepStrictEqual(cells(rows[0]), ['1', '00:00:00', 'OK', '', 'Starting']);
assert(!rows[0].hidden);

context.parseAndAddLine('#34 [2026-12-11 23:54:09] [DEBUG] [display] Loading image');
assert.deepStrictEqual(cells(rows[1]), ['34', '2026-12-11 23:54:09', 'DEBUG', 'display', 'Loading image']);
assert.strictEqual(rows[1].dataset.tag, 'display');
assert.strictEqual(rows[1].hidden, true);

context.parseAndAddLine('[2026-12-11 23:54:09] [OK   ] Weather data retrieved successfully');
assert.deepStrictEqual(cells(rows[2]), ['', '2026-12-11 23:54:09', 'OK', '', 'Weather data retrieved successfully']);

context.addMetaLine('=== Live Events ===');
assert.deepStrictEqual(cells(rows[3]), ['', '', '', '', '=== Live Events ===']);
assert.strictEqual(rows[3].className, 'meta');

context.parseAndAddLine('unformatted output');
assert.deepStrictEqual(cells(rows[4]), ['', '', '', '', 'unformatted output']);

context.selectedTag = 'display';
context.parseAndAddLine('#35 [00:00:01] [OK   ] [network] Connected');
assert.strictEqual(rows[5].hidden, true);
context.parseAndAddLine('#36 [00:00:01] [OK   ] [display] Ready');
assert(!rows[6].hidden);

assert(source.includes('<th class="col-sequence">Nr.</th>'));
assert(/for \(const line of arr\) \{\s*parseAndAddLine\(line\);/.test(source));
assert(source.includes("es.addEventListener('log', (e) => parseAndAddLine(e.data))"));
console.log('Event console tests passed');
