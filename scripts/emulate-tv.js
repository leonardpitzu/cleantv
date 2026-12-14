#!/usr/bin/env node
/*
 * scripts/emulate-tv.js - Runs Native Tv locally on macOS/Linux in a virtual TV environment.
 *
 * Runs the native daemon as it runs on a TV with no Node (TVWEB_NODE_FREE=1), on a
 * stand-in luna-send, a fixed system snapshot and a seeded Native Tv Home, allowing
 * developers to preview and interact with:
 *   - The Web Dashboard:      http://localhost:8080/
 *   - The TV setup demo:      http://localhost:8080/assets/google-tv/pages/setup/index.html?demo=1
 *     (the page the Homebrew Channel app opens; the TV's own app is the native client)
 *
 * Usage:
 *   node scripts/emulate-tv.js [--port 8080] [--model c2|b8|c3] [--open]
 *
 * Needs the host build first: python3 native-tv/build.py --service-only
 * (NATIVETV_DAEMON names another build).
 */
'use strict';

const child = require('child_process');
const fs = require('fs');
const http = require('http');
const net = require('net');
const os = require('os');
const path = require('path');

const ROOT = path.join(__dirname, '..');

// Parse command line arguments
const args = process.argv.slice(2);
let port = 8080;
let model = 'c2';
let autoOpen = false;
let simulatorApp = '';
let simulator = null;

for (let i = 0; i < args.length; i++) {
  if (args[i] === '--port' && args[i + 1]) { port = parseInt(args[++i], 10); }
  else if (args[i] === '--model' && args[i + 1]) { model = args[++i].toLowerCase(); }
  else if (args[i] === '--open') { autoOpen = true; }
  else if (args[i] === '--simulator' && args[i + 1]) { simulatorApp = args[++i]; }
  else if (args[i] === '--help' || args[i] === '-h') {
    console.log('Usage: node scripts/emulate-tv.js [options]');
    console.log('Options:');
    console.log('  --port <number>    HTTP port to bind (default: 8080)');
    console.log('  --model <c2|b8|c3> TV profile to simulate (default: c2)');
    console.log('  --open             Automatically open the dashboard in browser');
    console.log('  --simulator <app>  Also open the TV dashboard in LG\'s webOS TV Simulator (macOS .app)');
    process.exit(0);
  }
}

// The apps on the emulated TV, under their webOS ids. Each gets the appinfo.json a
// real TV has, from which the client finds the brand icon by title.
const APPS = [
  ['youtube.leanback.v4', 'YouTube'], ['netflix', 'Netflix'], ['amazon', 'Prime Video'],
  ['com.disney.disneyplus-prod', 'Disney+'], ['com.apple.appletv', 'Apple TV'],
  ['spotify-beehive', 'Spotify'], ['plex', 'Plex'], ['com.webos.app.browser', 'Web Browser']
].map(([id, title]) => ({ id, title }));

// Model profiles
const PROFILES = {
  c2: {
    name: 'LG C2 (OLED65C26LD - webOS 9.2)',
    modelName: 'OLED65C26LD',
    boardType: 'O22N_DVB_EU',
    firmwareVersion: '03.33.95',
    sdkVersion: '7.3.0',
    webosVersion: '9.2.0',
    webosMajor: 9,
    oled: true
  },
  b8: {
    name: 'LG B8 (OLED65B8SLC - webOS 4.4)',
    modelName: 'OLED65B8SLC',
    boardType: 'M16P_DVB_EU',
    firmwareVersion: '05.50.70',
    sdkVersion: '4.4.3',
    webosVersion: '4.4.3',
    webosMajor: 4,
    oled: true
  },
  c3: {
    name: 'LG C3 (OLED65C35LA - webOS 10.3)',
    modelName: 'OLED65C35LA',
    boardType: 'O23N_DVB_EU',
    firmwareVersion: '04.40.75',
    sdkVersion: '8.3.0',
    webosVersion: '10.3.1',
    webosMajor: 10,
    oled: true
  }
};

const profile = PROFILES[model] || PROFILES.c2;

function checkPortFree(p) {
  return new Promise(resolve => {
    const s = net.createServer();
    s.once('error', () => resolve(false));
    s.once('listening', () => { s.close(() => resolve(true)); });
    s.listen(p, '127.0.0.1');
  });
}

async function getAvailablePort(desiredPort) {
  if (await checkPortFree(desiredPort)) return desiredPort;
  console.log(`Port ${desiredPort} is in use; picking an available port...`);
  return new Promise(resolve => {
    const s = net.createServer();
    s.listen(0, '127.0.0.1', () => {
      const p = s.address().port;
      s.close(() => resolve(p));
    });
  });
}

async function main() {
  const chosenPort = await getAvailablePort(port);
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'nativetv-emulate-'));

  const webosVer = profile.webosVersion || profile.sdkVersion;

  const daemon = process.env.NATIVETV_DAEMON || path.join(ROOT, 'native-tv', 'build-host-ninja', 'cleantv-daemon');
  const fakeLuna = path.join(path.dirname(daemon), 'native-fake-luna-send');
  if (!fs.existsSync(daemon) || !fs.existsSync(fakeLuna)) {
    console.error('build the daemon first: python3 native-tv/build.py --service-only (or set NATIVETV_DAEMON)');
    process.exit(1);
  }

  // The assets as deploy.sh lays them out on the TV: the TV pages and apps, and
  // the phone dashboard beside them.
  const assets = path.join(root, 'assets');
  fs.cpSync(path.join(ROOT, 'native-tv', 'assets'), assets, { recursive: true });
  fs.copyFileSync(path.join(ROOT, 'native-tv', 'web', 'ui.html'), path.join(assets, 'ui.html'));
  fs.cpSync(path.join(ROOT, 'native-tv', 'web', 'ui'), path.join(assets, 'ui'), { recursive: true });

  // The TV's own files, under a root the daemon reads in place of /.
  const system = path.join(root, 'system');
  const files = {
    '/etc/issue': `webOS ${webosVer} \\n \\l\n`,
    '/etc/issue.net': `webOS ${webosVer}\n`,
    '/etc/starfish-release': `Starfish release ${webosVer} (broadway)\n`,
    '/var/luna/preferences/environmentCondition': JSON.stringify({ boardTypeStr: profile.boardType, socChip: profile.boardType })
  };
  for (const f of Object.keys(files)) {
    fs.mkdirSync(path.dirname(path.join(system, f)), { recursive: true });
    fs.writeFileSync(path.join(system, f), files[f]);
  }
  for (const d of ['tmp/snapshots/netflix', 'tmp/snapshots/youtube', 'tmp/snapshots/plex', 'var/luna/preferences']) {
    fs.mkdirSync(path.join(system, d), { recursive: true });
  }
  for (const app of APPS) {
    const dir = path.join(system, 'usr/palm/applications', app.id);
    fs.mkdirSync(dir, { recursive: true });
    fs.writeFileSync(path.join(dir, 'appinfo.json'), JSON.stringify(
      { id: app.id, title: app.title, type: 'web', main: 'index.html', version: '1.0.0', vendor: 'LG Electronics' }));
  }
  fs.mkdirSync(path.join(root, 'proc', 'net'), { recursive: true });
  fs.mkdirSync(path.join(root, 'var', 'lib', 'cleantv'), { recursive: true });
  const dataDir = path.join(root, 'var', 'lib', 'cleantv');

  // The same system snapshot every run, in place of a procfs read.
  const nativeSystem = JSON.parse(fs.readFileSync(path.join(ROOT, 'native-tv', 'tests', 'fixtures', 'system-metrics.json'), 'utf8')).expected;
  nativeSystem.temp = 42;
  nativeSystem.tempMillidegrees = 42000;
  fs.writeFileSync(path.join(root, 'native-system.json'), JSON.stringify(nativeSystem));

  if (profile.oled) {
    fs.writeFileSync(path.join(system, 'var/luna/preferences/paneltype_oled'), '');
  }

  const dummyJpg = Buffer.from('/9j/4AAQSkZJRgABAQEASABIAAD/2wBDAP//////////////////////////////////////////////////////////////////////////////////////wgALCAABAAEBAREA/8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQABPxA=', 'base64');
  fs.writeFileSync(path.join(system, 'tmp/snapshots/netflix/snap.jpg'), dummyJpg);
  fs.writeFileSync(path.join(system, 'tmp/snapshots/youtube/snap.jpg'), dummyJpg);
  fs.writeFileSync(path.join(system, 'tmp/snapshots/plex/snap.jpg'), dummyJpg);


  // Config with full controls enabled
  const cfg = path.join(dataDir, 'config.json');
  fs.writeFileSync(cfg, JSON.stringify({
    port: chosenPort,
    host: '0.0.0.0',
    allowControl: true,
    allowPower: true,
    allowExperimentalHome: true,
    token: ''
  }, null, 2));

  // Seed Native Tv Home config as enabled
  const homeCfg = {
    enabled: true,
    rows: ['app', 'dev', 'ch'],
    order: { app: [], dev: [], ch: [] },
    sort: { app: 'custom', dev: 'custom', ch: 'custom' },
    hidden: {
      app: [
        'com.webos.app.lgchannels',
        'com.webos.app.sportsteamsettings',
        'com.webos.app.lifeonscreen',
        'amazon.alexa.view',
        'com.webos.app.camera'
      ],
      dev: [],
      ch: []
    },
    channels: [
      { id: '1_1_1_0_0_0_0', name: 'BBC One HD', number: '1' },
      { id: '1_1_2_0_0_0_0', name: 'BBC Two HD', number: '2' },
      { id: '1_1_3_0_0_0_0', name: 'ITV1 HD', number: '3' }
    ],
    hintSeen: true,
    picture: false
  };
  fs.writeFileSync(path.join(dataDir, 'home.json'), JSON.stringify(homeCfg, null, 2));

  console.log(`\n======================================================`);
  console.log(`  📺 Starting Native Tv TV Emulator`);
  console.log(`  TV Model: ${profile.name}`);
  console.log(`  Local Port: ${chosenPort}`);
  console.log(`======================================================\n`);

  const srv = child.spawn(daemon, [
    '--config', cfg, '--heartbeat', path.join(root, 'cleantv.beat'), '--workers', '12', '--listen',
    '--assets-root', assets, '--proc-root', path.join(root, 'proc'), '--system-root', system
  ], {
    env: Object.assign({}, process.env, {
      TVWEB_NODE_FREE: '1',
      TVWEB_LUNA_SEND: fakeLuna,
      NATIVETV_FAKE_LUNA_MODE: 'emulator',
      NATIVETV_FAKE_LUNA_APPS: JSON.stringify(APPS),
      TVWEB_DATA_DIR: dataDir,
      TVWEB_STATS_SYSTEM_JSON: path.join(root, 'native-system.json')
    })
  });

  srv.stdout.on('data', d => {
    const s = d.toString();
    if (s.includes('[WARN]') || s.includes('[ERR]')) {
      process.stdout.write(s);
    }
  });

  srv.stderr.on('data', d => {
    process.stderr.write(d);
  });

  function cleanup() {
    console.log('\nStopping emulator...');
    try { srv.kill('SIGKILL'); } catch (e) {}
    try { fs.rmSync(root, { recursive: true, force: true }); } catch (e) {}
    process.exit(0);
  }

  process.on('SIGINT', cleanup);
  process.on('SIGTERM', cleanup);
  process.on('exit', () => {
    try { srv.kill('SIGKILL'); } catch (e) {}
    try { if (simulator) simulator.kill(); } catch (e) {}
  });

  // Wait for server to bind
  const base = `http://localhost:${chosenPort}`;
  let ready = false;
  for (let i = 0; i < 40; i++) {
    await new Promise(r => setTimeout(r, 250));
    try {
      await new Promise((resolve, reject) => {
        http.get(`${base}/api/stats`, res => {
          if (res.statusCode === 200) resolve();
          else reject(new Error('status ' + res.statusCode));
        }).on('error', reject);
      });
      ready = true;
      break;
    } catch (e) {}
  }

  if (!ready) {
    console.error('Failed to start server within 10 seconds.');
    cleanup();
    return;
  }

  console.log(`\n✨ TV Emulator is READY! Open these in your browser:\n`);
  console.log(`  🌐 Web Dashboard:      ${base}/`);
  const setup = `${base}/assets/google-tv/pages/setup/index.html?demo=1`;
  console.log(`  📺 TV setup demo:      ${setup}`);
  console.log(`\n  (Press Ctrl+C to stop the emulator)\n`);

  if (simulatorApp) {
    // The simulator takes the app's folder, then its launch parameters.
    const binDir = path.join(simulatorApp, 'Contents', 'MacOS');
    const exe = path.join(binDir, fs.readdirSync(binDir)[0]);
    simulator = child.spawn(exe, [
      path.join(__dirname, 'simulator-apps', 'native-tv'),
      JSON.stringify({ url: setup })
    ], { stdio: 'ignore' });
  }

  if (autoOpen) {
    const cmd = process.platform === 'darwin' ? `open "${base}/"` : (process.platform === 'win32' ? `start "" "${base}/"` : `xdg-open "${base}/"`);
    child.exec(cmd);
  }
}

main().catch(err => {
  console.error(err);
  process.exit(1);
});
