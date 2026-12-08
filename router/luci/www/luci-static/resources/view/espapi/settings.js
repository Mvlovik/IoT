'use strict';
'require view';
'require rpc';
'require ui';

var callStatus = rpc.declare({ object: 'espapi', method: 'status', expect: {} });
var callSetServer = rpc.declare({ object: 'espapi', method: 'set_server', params: [ 'enabled', 'running' ], expect: {} });
var callSetInternet = rpc.declare({ object: 'espapi', method: 'set_internet', params: [ 'enabled' ], expect: {} });
var callTokenAdd = rpc.declare({ object: 'espapi', method: 'token_add', params: [ 'name', 'perms', 'admin' ], expect: {} });
var callTokenDel = rpc.declare({ object: 'espapi', method: 'token_del', params: [ 'name' ], expect: {} });
var callTokenPerms = rpc.declare({ object: 'espapi', method: 'token_perms', params: [ 'name', 'perms' ], expect: {} });

function check(res) {
    if (res && res.error)
        throw new Error(res.error);
    return res;
}

function notifyError(e) {
    ui.addNotification(null, E('p', {}, e.message || String(e)), 'danger');
}

function reload() {
    window.location.reload();
}

function action(promise) {
    return promise.then(check).then(reload).catch(notifyError);
}

return view.extend({
    load: function () {
        return callStatus().then(check);
    },

    render: function (st) {
        st = st || {};
        var running = !!st.running;
        var enabled = !!st.enabled;
        var internet = !!st.internet;
        var tokens = st.tokens || [];
        var host = window.location.hostname;
        var siteUrl = 'https://' + host + ':8443/';

        var rows = tokens.map(function (t) {
            var isAdmin = t.role === 'admin';
            return E('tr', { 'class': 'tr' }, [
                E('td', { 'class': 'td' }, t.name),
                E('td', { 'class': 'td' }, isAdmin ? 'Администратор' : t.role),
                E('td', { 'class': 'td', style: 'font-size:11px' },
                  isAdmin ? 'все права' : (t.perms || '—')),
                E('td', { 'class': 'td' }, t.type),
                E('td', { 'class': 'td', style: 'text-align:right;white-space:nowrap' }, [
                    isAdmin ? E('span', { style: 'color:#888;margin-right:8px' }, 'все права') :
                    E('button', {
                        'class': 'cbi-button',
                        click: function () {
                            var p = window.prompt(
                                'Права для «' + t.name + '» через запятую:\n' +
                                'config_read, config_write, light, devices, water, ' +
                                'water_control, relays, settings, telemetry',
                                t.perms || ''
                            );
                            if (p === null) return;
                            p = p.split(',').map(function (x) { return x.trim(); })
                                 .filter(function (x) { return x.length; }).join(',');
                            if (!p) { notifyError(new Error('нужно хотя бы одно право')); return; }
                            action(callTokenPerms(t.name, p));
                        }
                    }, 'Права'),
                    ' ',
                    E('button', {
                        'class': 'cbi-button cbi-button-remove',
                        click: function () {
                            if (!confirm('Отозвать ключ «' + t.name + '»?')) return;
                            action(callTokenDel(t.name));
                        }
                    }, 'Отозвать')
                ])
            ]);
        });

        if (!rows.length) {
            rows.push(E('tr', { 'class': 'tr' }, [
                E('td', { 'class': 'td', colspan: 5, style: 'color:#888' }, 'ключей нет')
            ]));
        }

        var nameInput = E('input', {
            type: 'text',
            placeholder: 'имя (например, phone)',
            style: 'min-width:180px'
        });

        var permChecks = [
            [ 'config_read', 'чтение конфига', true ],
            [ 'config_write', 'запись конфига', true ],
            [ 'light', 'свет', true ],
            [ 'water', 'станция: мониторинг', true ],
            [ 'water_control', 'станция: управление', false ],
            [ 'devices', 'устройства', false ],
            [ 'relays', 'реестр реле', false ],
            [ 'settings', 'настройки', false ],
            [ 'telemetry', 'телеметрия', false ]
        ].map(function (p) {
            var cb = E('input', { type: 'checkbox', 'data-perm': p[0] });
            cb.checked = p[2];
            return E('label', { style: 'margin-right:12px;white-space:nowrap' }, [
                cb, ' ' + p[1]
            ]);
        });

        var adminCb = E('input', {
            type: 'checkbox',
            change: function () {
                permChecks.forEach(function (label) {
                    var cb = label.querySelector('input[data-perm]');
                    if (cb) cb.disabled = adminCb.checked;
                });
            }
        });
        var adminLabel = E('label', { style: 'display:block;margin:8px 0;font-weight:bold' }, [
            adminCb, ' Администратор — все права, включая управление ключами'
        ]);

        var inetCb = E('input', {
            type: 'checkbox',
            change: function (ev) {
                action(callSetInternet(ev.target.checked));
            }
        });
        inetCb.checked = internet;

        var body = E('div', { 'class': 'cbi-map' }, [
            E('h2', {}, 'IoT'),
            E('div', { 'class': 'cbi-map-descr' }, [
                'HTTPS-сервер умного дома. Сайт: ',
                E('a', { href: siteUrl, target: '_blank' }, siteUrl)
            ]),

            E('div', { 'class': 'cbi-section' }, [
                E('h3', {}, 'Веб-сервер'),
                E('table', { 'class': 'table' }, [
                    E('tr', { 'class': 'tr' }, [
                        E('td', { 'class': 'td' }, 'Состояние'),
                        E('td', { 'class': 'td', style: 'color:' + (running ? '#3fb950' : '#f85149') },
                          running ? 'работает' : 'остановлен')
                    ]),
                    E('tr', { 'class': 'tr' }, [
                        E('td', { 'class': 'td' }, 'Автозапуск'),
                        E('td', { 'class': 'td' }, enabled ? 'включён' : 'выключен')
                    ])
                ]),
                E('div', { 'class': 'cbi-page-actions' }, [
                    E('button', {
                        'class': 'cbi-button cbi-button-apply',
                        click: function () { action(callSetServer(enabled, !running)); }
                    }, running ? 'Остановить' : 'Запустить'),
                    E('button', {
                        'class': 'cbi-button',
                        click: function () { action(callSetServer(!enabled, running)); }
                    }, enabled ? 'Выключить автозапуск' : 'Включить автозапуск')
                ])
            ]),

            E('div', { 'class': 'cbi-section' }, [
                E('h3', {}, 'Доступ из интернета'),
                E('label', { style: 'display:block;margin:8px 0' }, [
                    inetCb,
                    ' разрешить порты 443 и 8443 с WAN'
                ]),
                E('div', { 'class': 'cbi-map-descr' },
                  'Выключение затрагивает только интернет; доступ из LAN остаётся. ' +
                  'Сейчас: ' + (internet ? 'доступен из интернета' : 'только LAN'))
            ]),

            E('div', { 'class': 'cbi-section' }, [
                E('h3', {}, 'API-ключи'),
                E('table', { 'class': 'table' }, [
                    E('tr', { 'class': 'tr' }, [
                        E('th', { 'class': 'th' }, 'Имя'),
                        E('th', { 'class': 'th' }, 'Роль'),
                        E('th', { 'class': 'th' }, 'Права'),
                        E('th', { 'class': 'th' }, 'Тип'),
                        E('th', { 'class': 'th' }, '')
                    ])
                ].concat(rows)),
                E('h4', {}, 'Создать ключ'),
                E('div', { style: 'margin:8px 0' }, [ nameInput ]),
                E('div', { style: 'margin:8px 0' }, permChecks),
                E('div', { 'class': 'cbi-map-descr' },
                  'Администраторы добавляются только здесь, через LuCI на роутере (локальная сеть). ' +
                  'Через веб-сайт роль администратора выдать нельзя.'),
                E('div', { style: 'margin:8px 0' }, [ adminLabel ]),
                E('button', {
                    'class': 'cbi-button cbi-button-apply',
                    click: function () {
                        var name = nameInput.value.trim();
                        if (!/^[A-Za-z0-9_.-]{1,32}$/.test(name)) {
                            notifyError(new Error('имя: A-Z, 0-9, _ . - (до 32 символов)'));
                            return;
                        }
                        var admin = adminCb.checked;
                        var perms = [];
                        permChecks.forEach(function (label) {
                            var cb = label.querySelector('input[data-perm]');
                            if (cb && cb.checked) perms.push(cb.getAttribute('data-perm'));
                        });
                        if (!admin && !perms.length) { notifyError(new Error('выберите хотя бы одно право')); return; }
                        callTokenAdd(name, admin ? '' : perms.join(','), admin).then(check).then(function (res) {
                            var key = res.token;
                            var input = E('input', {
                                type: 'text', value: key, readonly: 'readonly',
                                style: 'width:100%;font-family:monospace'
                            });
                            ui.showModal('Новый API-ключ', [
                                E('p', {}, 'Ключ показывается один раз. Скопируйте его на устройство.'),
                                input,
                                E('div', { 'class': 'right' }, [
                                    E('button', {
                                        'class': 'cbi-button',
                                        click: function () {
                                            if (navigator.clipboard) navigator.clipboard.writeText(key);
                                        }
                                    }, 'Копировать'),
                                    E('button', {
                                        'class': 'cbi-button cbi-button-apply',
                                        click: function () { ui.hideModal(); reload(); }
                                    }, 'Готово')
                                ])
                            ]);
                        }).catch(notifyError);
                    }
                }, 'Создать ключ')
            ])
        ]);

        return body;
    },

    handleSave: null,
    handleSaveApply: null,
    handleReset: null
});
