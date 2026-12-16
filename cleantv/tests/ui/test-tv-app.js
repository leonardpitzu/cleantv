/**
 * test-tv-app.js - The TV app's page: the markup and app.js agree on element ids and tabs,
 * the routes the script calls are in the route manifest, and the page loads nothing the
 * daemon does not put inline.
 */

var assert = require('assert');
var fs = require('fs');
var path = require('path');

console.log('Running test-tv-app.js ...');

var root = path.join(__dirname, '..', '..');
var html = fs.readFileSync(path.join(root, 'web', 'ui.html'), 'utf8');
var script = fs.readFileSync(path.join(root, 'web', 'ui', 'app.js'), 'utf8');
var manifest = JSON.parse(fs.readFileSync(path.join(root, 'contract', 'routes.json'), 'utf8'));

var ids = {};
html.replace(/\sid="([^"]+)"/g, function (whole, id) {
  assert(!ids[id], id + ' is used once in ui.html');
  ids[id] = true;
});

(function testIdsTheScriptReads() {
  var seen = 0;
  script.replace(/\bq\('([a-z0-9-]+)'\)/g, function (whole, id) {
    assert(ids[id], 'app.js reads #' + id + ', which ui.html has');
    seen++;
  });
  assert(seen > 30, 'app.js reads the page by id');
  console.log('  ok: ' + seen + ' element reads match ui.html');
})();

(function testTabs() {
  var match = /var TABS = \[([^\]]*)\]/.exec(script);
  assert(match, 'app.js declares its tabs');
  var tabs = match[1].split(',').map(function (part) { return part.trim().replace(/'/g, ''); });
  assert.deepStrictEqual(tabs, ['updates', 'privacy', 'services', 'bluetooth', 'mqtt'], 'the five tabs, in rail order');
  var rail = [];
  html.replace(/<button class="tab" id="tab-(\w+)" data-tab="(\w+)"/g, function (whole, id, tab) {
    assert.strictEqual(id, tab, 'tab-' + id + ' names its own tab');
    rail.push(tab);
  });
  assert.deepStrictEqual(rail, tabs, 'the rail has a button per tab, in order');
  tabs.forEach(function (tab) {
    assert(ids['panel-' + tab], 'panel-' + tab + ' is in ui.html');
  });
  console.log('  ok: rail and panels agree');
})();

(function testRoutesAreInTheManifest() {
  var known = {};
  manifest.routes.forEach(function (route) {
    route.paths.forEach(function (one) { known[one] = true; });
  });
  var called = {};
  script.replace(/'(\/api\/[a-z/]+)/g, function (whole, route) { called[route] = true; });
  Object.keys(called).forEach(function (route) {
    assert(known[route], 'app.js calls ' + route + ', which contract/routes.json lists');
  });
  assert(called['/api/updates'] && called['/api/privacy'] && called['/api/services'] &&
    called['/api/bluetooth'] && called['/api/settings'],
    'each tab loads its route');
  console.log('  ok: ' + Object.keys(called).length + ' routes are in the manifest');
})();

(function testOneResponse() {
  var outside = [];
  html.replace(/\s(?:src|href)="([^"#]+)"/g, function (whole, url) {
    if (url !== '/assets/ui/app.css' && url !== '/assets/ui/app.js') outside.push(url);
  });
  assert.deepStrictEqual(outside, [], 'the page fetches nothing besides the parts the daemon inlines');
  assert(/<link rel="stylesheet" href="\/assets\/ui\/app\.css">\n/.test(html), 'the stylesheet tag is the form the daemon inlines');
  assert(/<script src="\/assets\/ui\/app\.js"><\/script>\n/.test(html), 'the script tag is the form the daemon inlines');
  console.log('  ok: one response');
})();

// webOS's web app manager shows no JavaScript dialogs: window.confirm returns
// false at once there, so a question behind one never gets an answer.
(function testNoBrowserDialogs() {
  assert(!/\b(?:alert|confirm|prompt)\s*\(/.test(script.replace(/\/\/.*$/gm, '')),
    'app.js asks its questions in the page, not with alert, confirm or prompt');
  console.log('  ok: no browser dialogs');
})();

console.log('test-tv-app.js passed');
