/*
 * The cleanTV TV app: four tabs over the server on 127.0.0.1. Strict ES5, for
 * the TV's own browser (webOS 3 runs Chrome 38): no fetch, no closest, no ES6.
 * The remote's arrow keys move a focus ring; OK presses; Back returns to the
 * tabs, then leaves the app.
 */
(function () {
  'use strict';

  function q(id) { return document.getElementById(id); }

  function esc(value) {
    return String(value === null || value === undefined ? '' : value).replace(/[&<>"']/g, function (c) {
      return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c];
    });
  }

  // The element itself or the nearest ancestor that has the attribute.
  function withAttribute(element, name) {
    while (element && element.nodeType === 1) {
      if (element.hasAttribute(name)) return element;
      element = element.parentNode;
    }
    return null;
  }

  function hasClass(element, name) {
    return (' ' + element.className + ' ').indexOf(' ' + name + ' ') !== -1;
  }

  function setClass(element, name, on) {
    var classes = element.className ? element.className.split(/\s+/) : [];
    var kept = [];
    for (var i = 0; i < classes.length; i++) if (classes[i] && classes[i] !== name) kept.push(classes[i]);
    if (on) kept.push(name);
    element.className = kept.join(' ');
  }

  // done(error, reply): reply is the parsed JSON.
  function request(method, path, body, done) {
    var xhr = new XMLHttpRequest();
    var finished = false;
    function end(error, reply) {
      if (finished) return;
      finished = true;
      done(error, reply);
    }
    try {
      xhr.open(method, path, true);
      xhr.timeout = 60000;
      if (body !== null && body !== undefined) xhr.setRequestHeader('Content-Type', 'application/json');
      xhr.onreadystatechange = function () {
        if (xhr.readyState !== 4) return;
        if (!xhr.status) return end('the server did not answer');
        var reply = null;
        try { reply = JSON.parse(xhr.responseText); } catch (e) { reply = null; }
        if (!reply) return end('HTTP ' + xhr.status);
        if (xhr.status >= 400 || reply.ok === false) return end(reply.error || ('HTTP ' + xhr.status), reply);
        end(null, reply);
      };
      xhr.ontimeout = function () { end('the server took too long to answer'); };
      xhr.send(body === null || body === undefined ? null : JSON.stringify(body));
    } catch (e) {
      end(String(e && e.message ? e.message : e));
    }
  }

  function control(action, value, done) {
    var body = { action: action };
    if (value !== undefined) body.value = value;
    request('POST', '/api/control', body, done);
  }

  function showError(text) {
    var bar = q('error');
    bar.textContent = text || '';
    bar.hidden = !text;
  }

  // The TV's web app manager shows no alert or confirm dialog: window.confirm
  // returns false at once, so a question is asked in the page instead.
  var asked = null;

  function ask(question, yesLabel, onYes) {
    asked = { yes: onYes, from: document.activeElement };
    q('ask-text').textContent = question;
    q('ask-yes').textContent = yesLabel;
    q('ask').hidden = false;
    focus(q('ask-no'));
  }

  function answer(confirmed) {
    var open = asked;
    asked = null;
    q('ask').hidden = true;
    if (open && open.from && visible(open.from)) focus(open.from);
    if (confirmed && open) open.yes();
  }

  q('ask-yes').onclick = function () { answer(true); };
  q('ask-no').onclick = function () { answer(false); };

  function pill(text, kind) {
    return '<span class="pill' + (kind ? ' ' + kind : '') + '">' + esc(text) + '</span>';
  }

  function switchButton(on, attributes, disabled) {
    return '<button class="switch' + (on ? ' on' : '') + '" ' + attributes +
      (disabled ? ' disabled' : '') + '><span class="knob"></span></button>';
  }

  function setSwitch(element, on, disabled) {
    setClass(element, 'on', !!on);
    element.disabled = !!disabled;
  }

  function row(name, detail, right) {
    return '<div class="row"><div class="text"><div class="name">' + name + '</div>' +
      (detail ? '<div class="detail">' + detail + '</div>' : '') + '</div>' + (right || '') + '</div>';
  }

  function time(seconds) {
    if (!seconds) return '';
    var date = new Date(seconds * 1000);
    return date.toLocaleDateString() + ' ' + date.toLocaleTimeString().replace(/:\d\d(?=\D*$)/, '');
  }

  // ---------------------------------------------------------------- tabs

  var TABS = ['updates', 'privacy', 'services', 'bluetooth', 'mqtt'];
  var loaders = {};
  var currentTab = null;

  function showTab(name) {
    if (TABS.indexOf(name) === -1) name = 'updates';
    for (var i = 0; i < TABS.length; i++) {
      q('panel-' + TABS[i]).hidden = TABS[i] !== name;
      setClass(q('tab-' + TABS[i]), 'on', TABS[i] === name);
    }
    if (currentTab !== name) q('main').scrollTop = 0;
    currentTab = name;
    try { window.localStorage.setItem('cleantv.tab', name); } catch (e) {}
    showError('');
    loaders[name]();
  }

  // ---------------------------------------------------------------- Updates

  var updates = null;

  var LAYERS = [
    ['check', 'Update check', 'webOS looking for new software. It can still look once after a restart.'],
    ['automatic', 'Automatic software update', 'The switch in LG\'s settings.'],
    ['hosts', 'Update servers', 'LG\'s update servers in the TV\'s hosts file.'],
    ['firewall', 'Update server address', 'Traffic to LG\'s address is dropped, for software that ignores the hosts file.'],
    ['remoteSupport', 'Remote Support', 'LG\'s Remote Support servers and addresses.'],
    ['phone', 'Phone apps', 'A phone app paired with the TV starting an update.']
  ];

  function layerPill(key, value) {
    if (key === 'check' || key === 'automatic') {
      if (value === 'off') return pill('Off', 'good');
      if (value === 'on') return pill('On', 'warn');
      if (value === 'locked') return pill('Can\'t be changed');
      return pill('Unknown');
    }
    if (value === 'blocked') return pill('Blocked', 'good');
    if (value === 'open') return pill('Open', 'warn');
    if (value === 'next-start') return pill('From the next start');
    if (value === 'unsupported' || value === 'absent') return pill('Not on this TV');
    return pill('Unknown');
  }

  function renderUpdates(d) {
    updates = d;
    var toggle = q('upd-toggle');
    if (!d.available) {
      setSwitch(toggle, false, true);
      q('upd-note').textContent = 'The update block is not running in this server.';
      q('upd-layers').innerHTML = '';
      q('upd-found').innerHTML = '';
      q('upd-check').disabled = true;
      return;
    }
    setSwitch(toggle, d.blocked, false);
    q('upd-check').disabled = false;
    q('upd-note').textContent = d.blocked
      ? 'The TV is open for about 30 seconds at each start, before cleanTV runs. Blocking the update servers on the router as well closes that.'
      : 'Not blocked: the TV checks for, downloads and installs updates as LG intends.';

    var layers = d.layers || {};
    var html = '';
    for (var i = 0; i < LAYERS.length; i++) {
      html += row(esc(LAYERS[i][1]), esc(LAYERS[i][2]), layerPill(LAYERS[i][0], layers[LAYERS[i][0]]));
    }
    q('upd-layers').innerHTML = html;

    html = row('Update found by LG\'s updater',
      esc(d.found ? 'Its record is deleted at each check while updates are blocked.' : 'No update is waiting.'),
      d.found ? pill('Found', 'warn') : pill('None', 'good'));
    var downloads = d.downloads || [];
    if (!downloads.length) {
      html += row('Downloaded update files', '', pill('None', 'good'));
    }
    for (i = 0; i < downloads.length; i++) {
      html += row(esc(downloads[i].usb ? 'Update file from USB' : 'Downloaded update file'),
        '<code>' + esc(downloads[i].path) + '</code>',
        pill(Math.round((downloads[i].bytes || 0) / 1048576) + ' MB', downloads[i].usb ? '' : 'warn'));
    }
    html += row('Downloads cancelled',
      esc(d.lastCancel ? 'Last on ' + time(d.lastCancel) + '.' : 'A download LG\'s updater starts is cancelled within 30 seconds.'),
      pill(String(d.cancelled || 0)));
    var flags = d.flags || [];
    for (i = 0; i < flags.length; i++) {
      html += row(esc(flags[i] === 'force' ? 'Forced update flag' : 'Update debug flags'),
        'LG\'s flag file is on the TV.', pill('Set', 'warn'));
    }
    if (d.server) html += row('Update server type', 'A flag file points LG\'s updater at another server.', pill(d.server, 'warn'));
    if (d.installing) {
      html += row('An update was being installed', 'cleanTV does not stop an installation once it has started.', pill('Installing', 'bad'));
    }
    q('upd-found').innerHTML = html;
    q('upd-checked').textContent = d.checkedAt ? 'Checked ' + time(d.checkedAt) : '';
  }

  loaders.updates = function () {
    request('GET', '/api/updates', null, function (error, d) {
      if (error) return showError('Could not read the update block: ' + error);
      renderUpdates(d);
    });
  };

  function postUpdates(body, button) {
    button.disabled = true;
    q('upd-checked').textContent = 'Working…';
    request('POST', '/api/updates', body, function (error, d) {
      button.disabled = false;
      if (error) {
        showError('The update block could not be changed: ' + error);
        return loaders.updates();
      }
      renderUpdates(d);
    });
  }

  q('upd-toggle').onclick = function () {
    if (!updates) return;
    var button = this;
    if (!updates.blocked) return postUpdates({ blocked: true }, button);
    ask('Allow LG software updates again? The settings found before the block are put back.', 'Allow updates',
      function () { postUpdates({ blocked: false }, button); });
  };
  q('upd-check').onclick = function () { postUpdates({ check: true }, this); };

  // ---------------------------------------------------------------- Privacy

  var privacy = null;
  var customMode = 'add';

  var AD_BLOCK_DETAIL = {
    off: 'Nothing is blocked. LG\'s advertising and telemetry addresses work as normal.',
    ads: 'Advertising, tracking and diagnostics addresses are blocked. LG\'s app store and software updates still work.',
    full: 'LG\'s platform services are blocked as well, so the LG ThinQ app can no longer control the TV, and the app store and LG Channels may stop working.'
  };

  function renderSummary(d) {
    var simple = d.simple;
    if (!simple) { q('pv-summary').innerHTML = ''; return; }
    var html = row(esc(simple.total
      ? (simple.total === 1 ? '1 thing is still on' : simple.total + ' things are still on')
      : 'Tracking and ads are off'),
      esc(simple.total ? 'Switching it all off includes blocking LG\'s ad and tracking servers.'
        : 'If an LG update switches anything back on, it shows here.'), '');
    var areas = simple.areas || [];
    for (var i = 0; i < areas.length; i++) {
      var items = areas[i].items || [];
      var labels = [];
      for (var j = 0; j < items.length; j++) labels.push(items[j].label);
      html += row(esc(areas[i].name), esc(areas[i].detail) +
        (labels.length ? '<br>Still on: ' + esc(labels.join(', ')) : ''),
        items.length ? pill(items.length + ' on', 'warn') : pill('Off', 'good'));
    }
    if (simple.kept && simple.kept.length) {
      html += '<div class="detail">Left on because they run features: ' + esc(simple.kept.join(', ')) + '.</div>';
    }
    html += '<div class="actions"><button class="btn" id="pv-all-off"' +
      (!simple.total ? ' disabled' : '') + '>' +
      (simple.total ? 'Switch it all off' : 'All switched off') + '</button></div>';
    q('pv-summary').innerHTML = html;
  }

  function customStatus(custom, mode) {
    if (!custom || (!custom.file && !custom.count)) return 'None saved.';
    var text = (custom.file ? custom.file + ': ' : '') + custom.count + (custom.count === 1 ? ' name. ' : ' names. ');
    if (!custom.enabled) return text + 'Off: nothing in it is blocked.';
    if (mode === 'off') return text + 'Nothing is blocked while the blocker is off.';
    return text + (custom.mode === 'add'
      ? 'Blocked as well as cleanTV\'s ' + custom.ownCount + ' for this level.'
      : 'Blocked in place of cleanTV\'s ' + custom.ownCount + ' for this level.') +
      ' The blocker blocks ' + custom.blocked + ' names.';
  }

  function markSegments(box, attribute, value) {
    var buttons = box.getElementsByTagName('button');
    for (var i = 0; i < buttons.length; i++) setClass(buttons[i], 'on', buttons[i].getAttribute(attribute) === value);
  }

  function renderAdBlock(d) {
    var adblock = d.adblock || {};
    var mode = adblock.mode || (adblock.enabled ? 'full' : 'off');
    q('ab-detail').textContent = AD_BLOCK_DETAIL[mode] || '';
    markSegments(q('ab-modes'), 'data-mode', mode);
    var custom = adblock.custom || null;
    setSwitch(q('abc-enabled'), custom && custom.enabled, !custom);
    markSegments(q('abc-modes'), 'data-mode', custom ? custom.mode : customMode);
    q('abc-detail').textContent = customStatus(custom, mode);
    q('abc-clear').hidden = !custom;
  }

  function settingRows(rows) {
    var html = '';
    for (var i = 0; i < rows.length; i++) {
      html += row(esc(rows[i].title), esc(rows[i].desc),
        switchButton(rows[i].on, 'data-lg-setting="' + esc(rows[i].id) + '" data-next="' + (rows[i].on ? '0' : '1') + '"'));
    }
    return html;
  }

  function renderLgSettings(rows) {
    var promotions = [], uploads = [], anyOn = false;
    for (var i = 0; i < rows.length; i++) {
      if (rows[i].section === 'promotions') { promotions.push(rows[i]); anyOn = anyOn || !!rows[i].on; }
      else if (rows[i].section === 'uploads') uploads.push(rows[i]);
    }
    q('pv-promo').innerHTML = promotions.length
      ? row('All LG ads and promotions', 'Every ad and promotion below, together.',
        switchButton(anyOn, 'data-lg-ads="' + (anyOn ? '0' : '1') + '"')) + settingRows(promotions)
      : row('Not on this TV', '', '');
    q('pv-uploads').innerHTML = uploads.length ? settingRows(uploads) : row('Not on this TV', '', '');
  }

  function renderAdvertising(d) {
    var ad = d.advertisingId || {};
    var readable = ad.available !== false;
    var lmtKnown = readable || !!ad.lmtKnown;
    var html = row('Advertising ID',
      esc(ad.stopped ? 'LG\'s advertising service is not running, so it is not handing out an ID.'
        : !readable ? 'This firmware does not answer the call that reads it.'
        : ad.present ? 'The value is not shown here.' : 'No identifier is assigned.'),
      ad.stopped ? pill('Not running', 'good') : !readable ? pill('Not readable')
        : ad.present ? pill('Assigned', 'warn') : pill('None', 'good'));
    html += row(esc(ad.limitTrackingLabel || 'Limit ad tracking'),
      esc(lmtKnown ? (ad.limitTrackingDetail || '') : 'Read from the same call, so it is unknown here.'),
      !lmtKnown ? pill('Unknown')
        : switchButton(ad.limitTracking, 'data-lmt="' + (ad.limitTracking ? '0' : '1') + '"'));
    q('pv-adid').innerHTML = html;
    q('pv-reset-adid').disabled = !readable;
    q('pv-clear-cookies').disabled = !readable;
  }

  function renderRecognition(d) {
    var acr = d.acr || {};
    var html = row('Recognition consents', 'Whether LG\'s content recognition (ACR) is allowed.',
      pill(acr.consentOn ? 'On' : 'Off', acr.consentOn ? 'warn' : 'good'));
    html += row('Recognition service', 'acr2, which samples what is on screen to target ads.',
      acr.active ? pill('Recognizing', 'warn') : acr.running ? pill('Running, idle') : pill('Not running', 'good'));
    html += row('Screen capturing', 'Frames taken from the screen for recognition.',
      pill(acr.capturing ? 'Capturing' : 'Stopped', acr.capturing ? 'warn' : 'good'));
    if (d.microphone) {
      html += row(esc(d.microphone.label), esc(d.microphone.detail),
        pill(d.microphone.on ? 'On' : 'Off', d.microphone.on ? 'warn' : 'good'));
    }
    var daemons = d.daemons || [];
    for (var i = 0; i < daemons.length; i++) {
      if (daemons[i].onDemand) continue;
      html += row(esc(daemons[i].label), esc(daemons[i].detail) + (daemons[i].heldDown ? ' Kept stopped at start.' : ''),
        pill(daemons[i].running ? 'Running' : 'Stopped', daemons[i].running ? '' : 'good'));
    }
    q('pv-acr').innerHTML = html;
  }

  function renderConsent(d) {
    var consent = d.consent || { known: [], other: [] };
    var flags = (consent.known || []).concat(consent.other || []);
    var groups = d.consentGroups || [['unknown', '', '']];
    var html = '';
    for (var g = 0; g < groups.length; g++) {
      var id = groups[g][0], title = groups[g][1], note = groups[g][2];
      var inGroup = [], unnamed = [];
      for (var i = 0; i < flags.length; i++) {
        if ((flags[i].group || 'unknown') !== id) continue;
        // Flags with no agreement behind them are one line: a row each would say the same thing.
        if (id === 'unknown' && !flags[i].settable && !flags[i].documents) unnamed.push(flags[i]);
        else inGroup.push(flags[i]);
      }
      if (!inGroup.length && !unnamed.length) continue;
      if (title) html += '<h2>' + esc(title) + '</h2>';
      if (note) html += '<div class="detail">' + esc(note) + '</div>';
      for (i = 0; i < inGroup.length; i++) {
        var flag = inGroup[i];
        var detail = esc(flag.detail || '');
        if (flag.sharesWith && flag.sharesWith.length) {
          detail += ' Switching this off also switches off ' + esc(flag.sharesWith.join(', ')) + '.';
        }
        html += row(esc(flag.label || flag.key), detail,
          flag.settable
            ? switchButton(flag.enabled, 'data-consent="' + esc(flag.key) + '" data-next="' + (flag.enabled ? '0' : '1') + '"')
            : pill(flag.enabled ? 'On' : 'Off', flag.enabled ? 'warn' : 'good'));
      }
      if (unnamed.length) {
        var on = 0;
        for (i = 0; i < unnamed.length; i++) if (unnamed[i].enabled) on++;
        html += row(esc(unnamed.length === 1 ? '1 unidentified flag' : unnamed.length + ' unidentified flags'),
          'Recorded by the TV, tied to no agreement on this firmware and not writable.',
          pill(on ? on + ' on' : 'All off', on ? 'warn' : 'good'));
      }
    }
    if (!html) html = '<div class="detail">Could not read the agreements file.</div>';
    q('pv-consent').innerHTML = html;
  }

  function renderPrivacy(d) {
    privacy = d;
    renderSummary(d);
    renderAdBlock(d);
    renderLgSettings(d.lgSettings || []);
    renderAdvertising(d);
    renderRecognition(d);
    renderConsent(d);
  }

  loaders.privacy = function () {
    request('GET', '/api/privacy', null, function (error, d) {
      if (error) return showError('Could not read the privacy settings: ' + error);
      renderPrivacy(d);
    });
  };

  // Runs a control, then reads the tab again; a refusal is shown above.
  function controlThenReload(action, value, button) {
    if (button) button.disabled = true;
    control(action, value, function (error) {
      if (error) showError(error);
      loaders.privacy();
    });
  }

  function postCustom(body) {
    var message = q('abc-msg');
    message.textContent = 'Saving…';
    setClass(message, 'bad', false);
    request('POST', '/api/adblock/custom', body, function (error, reply) {
      if (error) {
        message.textContent = error.charAt(0).toUpperCase() + error.slice(1);
        setClass(message, 'bad', true);
      } else {
        message.textContent = reply && reply.skipped ? 'Saved. Left out ' + reply.skipped + ' lines that are not host names.' : 'Saved.';
      }
      loaders.privacy();
    });
  }

  q('ab-modes').onclick = function (event) {
    var button = withAttribute(event.target, 'data-mode');
    if (!button || !privacy) return;
    var mode = button.getAttribute('data-mode');
    var current = (privacy.adblock || {}).mode;
    if (mode === current) return;
    if (mode !== 'full') return controlThenReload('setAdBlock', mode, button);
    ask('Everything also blocks LG\'s platform services, so the LG ThinQ app can no longer control the TV, and the app store and LG Channels may stop working. Block everything?',
      'Block everything', function () { controlThenReload('setAdBlock', mode, button); });
  };
  q('abc-enabled').onclick = function () {
    var custom = privacy && privacy.adblock && privacy.adblock.custom;
    if (custom) postCustom({ enabled: !custom.enabled });
  };
  q('abc-modes').onclick = function (event) {
    var button = withAttribute(event.target, 'data-mode');
    if (!button) return;
    var mode = button.getAttribute('data-mode');
    var custom = privacy && privacy.adblock && privacy.adblock.custom;
    customMode = mode;
    if (custom && custom.mode !== mode) postCustom({ mode: mode });
    else markSegments(q('abc-modes'), 'data-mode', mode);
  };
  q('abc-save').onclick = function () {
    var text = q('abc-text').value;
    if (!/\S/.test(text)) {
      q('abc-msg').textContent = 'Type at least one name.';
      return;
    }
    var custom = privacy && privacy.adblock && privacy.adblock.custom;
    postCustom({ mode: custom ? custom.mode : customMode, text: text, file: 'typed on the TV' });
    q('abc-text').value = '';
  };
  q('abc-clear').onclick = function () {
    ask('Delete the custom list from the TV?', 'Delete list', function () {
      customMode = 'add';
      postCustom({ clear: true });
    });
  };

  function adAction(action, question, yesLabel, button) {
    ask(question, yesLabel, function () { runAdAction(action, button); });
  }
  function runAdAction(action, button) {
    button.disabled = true;
    control(action, undefined, function (error, reply) {
      button.disabled = false;
      if (error) return showError(error);
      if (action === 'resetAdId') {
        q('pv-ad-msg').textContent = reply.changed
          ? 'Reset: the TV issued a new identifier.' : 'The reset was accepted, but the identifier did not change.';
      } else {
        q('pv-ad-msg').textContent = 'Cleared.';
      }
      window.setTimeout(loaders.privacy, 800);
    });
  }
  q('pv-reset-adid').onclick = function () { adAction('resetAdId', 'Reset the advertising ID?', 'Reset', this); };
  q('pv-clear-cookies').onclick = function () { adAction('clearAdCookies', 'Clear the ad cookies?', 'Clear', this); };

  // The rows drawn from the server's reply, delegated as they are redrawn on each load.
  q('panel-privacy').addEventListener('click', function (event) {
    var target = event.target;
    var button;
    if ((button = withAttribute(target, 'data-lg-setting'))) {
      controlThenReload('lgSetting', { id: button.getAttribute('data-lg-setting'), on: button.getAttribute('data-next') === '1' }, button);
    } else if ((button = withAttribute(target, 'data-lg-ads'))) {
      controlThenReload('lgAds', button.getAttribute('data-lg-ads') === '1', button);
    } else if ((button = withAttribute(target, 'data-lmt'))) {
      controlThenReload('limitAdTracking', button.getAttribute('data-lmt') === '1', button);
    } else if ((button = withAttribute(target, 'data-consent'))) {
      controlThenReload('consent', { key: button.getAttribute('data-consent'), enabled: button.getAttribute('data-next') === '1' }, button);
    } else if (target.id === 'pv-all-off') {
      target.disabled = true;
      target.textContent = 'Switching off…';
      controlThenReload('privacyAllOff', undefined, target);
    }
  });

  // ---------------------------------------------------------------- Services

  var services = [];

  function renderServices(d) {
    services = d.services || [];
    if (d.supported === false) {
      q('svc-list').innerHTML = row('Not supported', 'This TV\'s software cannot switch its services.', '');
      return;
    }
    var html = '';
    for (var i = 0; i < services.length; i++) {
      var service = services[i];
      html += row(esc(service.title) + (service.badge ? ' ' + pill(service.badge) : ''),
        esc(service.desc) + (service.unit ? ' <code>' + esc(service.unit) + '</code>' : '') +
        '<br>' + (service.running ? 'Running now.' : 'Not running.'),
        switchButton(!service.disabled, 'data-service="' + esc(service.id) + '"'));
    }
    q('svc-list').innerHTML = html || row('No services', '', '');
  }

  loaders.services = function () {
    request('GET', '/api/services', null, function (error, d) {
      if (error) return showError('Could not read the services: ' + error);
      renderServices(d);
    });
  };

  q('svc-list').addEventListener('click', function (event) {
    var button = withAttribute(event.target, 'data-service');
    if (!button) return;
    var id = button.getAttribute('data-service');
    var disabled = hasClass(button, 'on');
    button.disabled = true;
    request('POST', '/api/services/toggle', { id: id, disabled: disabled }, function (error) {
      if (error) showError('Could not switch the service: ' + error);
      loaders.services();
    });
  });

  // ---------------------------------------------------------------- Bluetooth

  function renderBluetooth(d) {
    var devices = d.devices || [];
    var html = '';
    for (var i = 0; i < devices.length; i++) {
      var device = devices[i];
      html += row(esc(device.name), device.connected ? 'Connected.' : 'Paired, not connected.',
        switchButton(d.reconnect === device.address, 'data-bluetooth="' + esc(device.address) + '"'));
    }
    q('bt-list').innerHTML = html ||
      row('No paired speaker or headphones', 'A device paired in the TV\'s Bluetooth settings shows here.', '');
  }

  loaders.bluetooth = function () {
    request('GET', '/api/bluetooth', null, function (error, d) {
      if (error) return showError('Could not read the Bluetooth devices: ' + error);
      renderBluetooth(d);
    });
  };

  q('bt-list').addEventListener('click', function (event) {
    var button = withAttribute(event.target, 'data-bluetooth');
    if (!button) return;
    var chosen = hasClass(button, 'on') ? 'off' : button.getAttribute('data-bluetooth');
    button.disabled = true;
    control('bluetooth_reconnect', chosen, function (error) {
      if (error) showError('Could not change Bluetooth reconnect: ' + error);
      loaders.bluetooth();
    });
  });

  // ---------------------------------------------------------------- MQTT

  var settings = null;

  function connectionText(status) {
    if (!status) return '';
    if (status.state === 'connected') return 'Connected to ' + (status.broker || 'the broker') + (status.tls ? ' over TLS.' : '.');
    if (status.state === 'disabled') return 'Off.';
    return (status.detail || status.state || '') + (status.broker ? ' (' + status.broker + ')' : '');
  }

  function renderSettings(d) {
    settings = d;
    var mqtt = d.mqtt || {}, device = d.device || {};
    q('mq-status').textContent = connectionText(d.status);
    setSwitch(q('mq-enabled'), mqtt.enabled);
    setSwitch(q('mq-tls'), mqtt.tls);
    setSwitch(q('mq-verify'), mqtt.tlsRejectUnauthorized);
    q('mq-host').value = mqtt.host || '';
    q('mq-port').value = mqtt.port === null || mqtt.port === undefined ? '' : mqtt.port;
    q('mq-user').value = mqtt.username || '';
    q('mq-pass').value = '';
    q('mq-pass-label').textContent = mqtt.passwordSet
      ? 'Password (one is set; left empty, it is kept)' : 'Password (kept on the TV in plain text)';
    q('mq-prefix').value = mqtt.topicPrefix || '';
    q('mq-disc').value = mqtt.discoveryPrefix || '';
    q('mq-devid').value = device.id || '';
    q('mq-devname').value = device.name || '';
  }

  loaders.mqtt = function () {
    request('GET', '/api/settings', null, function (error, d) {
      if (error) return showError('Could not read the MQTT settings: ' + error);
      renderSettings(d);
    });
  };

  function toggleSwitch() { setClass(this, 'on', !hasClass(this, 'on')); }
  q('mq-enabled').onclick = toggleSwitch;
  q('mq-tls').onclick = toggleSwitch;
  q('mq-verify').onclick = toggleSwitch;

  // Waits for the restarted server, then reads the settings again.
  function whenBack(tries) {
    window.setTimeout(function () {
      request('GET', '/api/caps', null, function (error) {
        if (error && tries > 1) return whenBack(tries - 1);
        q('mq-msg').textContent = error ? 'The server did not come back.' : 'Saved.';
        q('mq-save').disabled = false;
        loaders.mqtt();
      });
    }, 2000);
  }

  q('mq-save').onclick = function () {
    if (!settings) return;
    var mqtt = settings.mqtt || {};
    var body = {
      mqtt: {
        enabled: hasClass(q('mq-enabled'), 'on'),
        host: q('mq-host').value,
        port: q('mq-port').value === '' ? null : q('mq-port').value,
        tls: hasClass(q('mq-tls'), 'on'),
        tlsRejectUnauthorized: hasClass(q('mq-verify'), 'on'),
        username: q('mq-user').value,
        topicPrefix: q('mq-prefix').value,
        discoveryPrefix: q('mq-disc').value,
        // Not shown here; sent back as they are.
        telemetryIntervalMs: mqtt.telemetryIntervalMs || 30000,
        entities: mqtt.entities || {}
      },
      device: { id: q('mq-devid').value, name: q('mq-devname').value }
    };
    // An empty password field keeps the stored password rather than clearing it.
    if (q('mq-pass').value !== '' || !mqtt.passwordSet) body.mqtt.password = q('mq-pass').value;
    var button = this;
    button.disabled = true;
    q('mq-msg').textContent = 'Saving…';
    request('POST', '/api/settings', body, function (error) {
      if (error) {
        button.disabled = false;
        q('mq-msg').textContent = error;
        return;
      }
      q('mq-msg').textContent = 'Saved. The server is restarting…';
      whenBack(30);
    });
  };

  // ---------------------------------------------------------------- the remote

  function visible(element) {
    if (element.disabled || element.offsetWidth === 0 || element.offsetHeight === 0) return false;
    for (var node = element; node && node.nodeType === 1; node = node.parentNode) {
      if (node.hidden) return false;
    }
    return true;
  }

  function focusables(container) {
    var found = container.querySelectorAll('button, input, textarea');
    var list = [];
    for (var i = 0; i < found.length; i++) if (visible(found[i])) list.push(found[i]);
    return list;
  }

  // Keeps the focused element in view, with the panel's heading when it is the first.
  function reveal(element) {
    var main = q('main');
    if (!main.contains(element)) return;
    var box = element.getBoundingClientRect();
    var view = main.getBoundingClientRect();
    var margin = view.height * 0.15;
    var first = focusables(q('panel-' + currentTab))[0];
    if (element === first) main.scrollTop = 0;
    else if (box.top < view.top + margin) main.scrollTop -= view.top + margin - box.top;
    else if (box.bottom > view.bottom - margin) main.scrollTop += box.bottom - (view.bottom - margin);
  }

  function focus(element) {
    if (!element) return;
    element.focus();
    reveal(element);
  }

  // The nearest element in the direction pressed: distance along it, and twice
  // the distance across it, so a row's own switch wins over the next row.
  function nearest(from, list, key) {
    var a = from.getBoundingClientRect();
    var best = null, bestScore = Infinity;
    for (var i = 0; i < list.length; i++) {
      if (list[i] === from) continue;
      var b = list[i].getBoundingClientRect();
      var along, across;
      if (key === 40) { along = b.top - a.bottom; across = Math.max(0, a.left - b.right, b.left - a.right); if (b.top < a.top + 2) continue; }
      else if (key === 38) { along = a.top - b.bottom; across = Math.max(0, a.left - b.right, b.left - a.right); if (b.bottom > a.bottom - 2) continue; }
      else if (key === 39) { along = b.left - a.right; across = Math.max(0, a.top - b.bottom, b.top - a.bottom); if (b.left < a.left + 2) continue; }
      else { along = a.left - b.right; across = Math.max(0, a.top - b.bottom, b.top - a.bottom); if (b.right > a.right - 2) continue; }
      var score = Math.max(0, along) + 2 * across;
      if (score < bestScore) { bestScore = score; best = list[i]; }
    }
    return best;
  }

  var lastInPanel = {};

  // OK, or a click, on the tab already shown reads it again.
  q('rail').addEventListener('click', function (event) {
    var tab = withAttribute(event.target, 'data-tab');
    if (tab) showTab(tab.getAttribute('data-tab'));
  });

  document.addEventListener('focus', function (event) {
    var target = event.target;
    if (!target || target.nodeType !== 1) return;
    setClass(target, 'focus', true);
    if (hasClass(target, 'tab')) {
      if (target.getAttribute('data-tab') !== currentTab) showTab(target.getAttribute('data-tab'));
    } else if (q('main').contains(target)) lastInPanel[currentTab] = target;
  }, true);
  document.addEventListener('blur', function (event) {
    if (event.target && event.target.nodeType === 1) setClass(event.target, 'focus', false);
  }, true);

  function leave() {
    if (window.PalmSystem && typeof window.PalmSystem.platformBack === 'function') window.PalmSystem.platformBack();
    else window.close();
  }

  document.addEventListener('keydown', function (event) {
    var key = event.keyCode;
    var active = document.activeElement;
    var inRail = active && q('rail').contains(active);
    var typing = active && (active.tagName === 'INPUT' || active.tagName === 'TEXTAREA');

    // An open question keeps the remote to its two buttons; Back cancels it.
    if (asked) {
      if (key === 461 || key === 27) {
        event.preventDefault();
        answer(false);
      } else if (key >= 37 && key <= 40) {
        event.preventDefault();
        var choices = focusables(q('ask'));
        var choice = active && q('ask').contains(active) ? nearest(active, choices, key) : choices[choices.length - 1];
        if (choice) focus(choice);
      }
      return;
    }

    if (key === 461 || key === 27) {
      event.preventDefault();
      if (inRail || !active || active === document.body) leave();
      else focus(q('tab-' + currentTab));
      return;
    }
    if (key < 37 || key > 40) return;
    // Left and right move the text cursor; up and down leave a text area only from its first or last line.
    if (typing && (key === 37 || key === 39)) return;
    if (active && active.tagName === 'TEXTAREA') {
      if (key === 38 && active.value.lastIndexOf('\n', active.selectionStart - 1) !== -1) return;
      if (key === 40 && active.value.indexOf('\n', active.selectionEnd) !== -1) return;
    }
    event.preventDefault();
    if (!active || active === document.body) return focus(q('tab-' + currentTab));
    if (inRail) {
      if (key === 39) {
        var remembered = lastInPanel[currentTab];
        return focus(remembered && visible(remembered) ? remembered : focusables(q('panel-' + currentTab))[0]);
      }
      if (key === 38 || key === 40) {
        var index = TABS.indexOf(currentTab) + (key === 40 ? 1 : -1);
        if (index >= 0 && index < TABS.length) focus(q('tab-' + TABS[index]));
      }
      return;
    }
    var next = nearest(active, focusables(q('panel-' + currentTab)), key);
    if (next) focus(next);
    else if (key === 37) focus(q('tab-' + currentTab));
  });

  // ---------------------------------------------------------------- start

  request('GET', '/api/caps', null, function (error, caps) {
    if (!error && caps && caps.version) q('version').textContent = 'Version ' + caps.version;
  });
  var saved = null;
  try { saved = window.localStorage.getItem('cleantv.tab'); } catch (e) {}
  showTab(saved || 'updates');
  q('tab-' + currentTab).focus();
})();
