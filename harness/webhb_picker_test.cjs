// Exercise the exact fallback picker from the patch without a browser or PS5.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const patch = fs.readFileSync(path.join(__dirname, '../tools/webhb-compat-5c688a2.patch'), 'utf8')
  .replace(/\r\n/g, '\n');
const source = patch.split('--- a/webhb/web/whb.js\n')[1].split('\n--- ')[0]
  .split('\n').filter(line => line.startsWith('+') && !line.startsWith('+++'))
  .map(line => line.slice(1)).join('\n');
const elements = new Map();
const makeElement = () => ({style: {}, setAttribute() {}, appendChild() {}});
const $ = id => {
  if (!elements.has(id)) elements.set(id, makeElement());
  return elements.get(id);
};
let finishMkdir;
let mkdirMount;
const uses = [];
let finishBrowse;
const context = vm.createContext({
  $, WHB_API: '/api/whb', accessToken: () => '',
  api: () => new Promise(resolve => { finishBrowse = resolve; }),
  post: (_url, data) => {
    mkdirMount = data.mount;
    return new Promise(resolve => { finishMkdir = resolve; });
  },
  document: {createElement: makeElement, addEventListener() {}, removeEventListener() {}}
});
vm.runInContext(source, context);

async function check() {
  context.whbPickFolder({mount: 'usb0', drives: [{mount: 'usb0'}, {mount: 'usb1'}],
    onUse: (...args) => uses.push(args)});
  finishBrowse({mount: 'usb0', path: '', dirs: []});
  await Promise.resolve();
  $('pk-name').value = 'created';
  $('pk-create').onclick();
  assert.equal(mkdirMount, 'usb0');
  $('pk-drive').value = 'usb1';
  $('pk-drive').onchange();
  finishMkdir({path: 'created'});
  await Promise.resolve();
  assert.deepEqual(uses, [['usb0', 'created']]);
  assert.equal($('pk-drive').disabled, false);

  context.whbPickFolder({mount: 'usb0', path: 'old', drives: [{mount: 'usb0'}, {mount: 'usb1'}],
    startPath: () => 'new', onUse: (...args) => uses.push(args)});
  finishBrowse({mount: 'usb0', path: 'old', dirs: []});
  await Promise.resolve();
  $('pk-drive').value = 'usb1';
  $('pk-drive').onchange();
  $('pk-use').onclick();
  assert.deepEqual(uses, [['usb0', 'created']], 'pending browse must not confirm a destination');
  $('pk-name').value = 'unconfirmed';
  $('pk-create').onclick();
  assert.equal(mkdirMount, 'usb0', 'pending browse must not create a folder');
  finishBrowse({mount: 'usb1', path: 'new', dirs: []});
  await Promise.resolve();
  assert.equal($('pk-path').textContent, 'usb1/new');
  $('pk-use').onclick();
  assert.deepEqual(uses, [['usb0', 'created'], ['usb1', 'new']]);
}

check().then(() => console.log('WebHB picker destination test passed'), error => {
  console.error(error);
  process.exitCode = 1;
});
