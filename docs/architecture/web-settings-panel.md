# Web settings panel

The demo's settings panel is generated from the settings schema, so a key added anywhere in Lux appears in the panel
without any user interface code. It implements the rule that every option lives in settings, and makes that rule
testable.

## Generated descriptors

The `typescript` emitter of the settings generator writes two files next to the typed settings declarations:
`web/generated/settings_panel.mjs` and `web/generated/settings_panel.d.mts`. They describe every setting available on
the `web` platform. Run `python3 tools/settings/generate.py` after a schema change and commit the result. A key that
is not available on `web` never reaches the descriptors, so it can never appear in the panel.

Each descriptor carries the key, its group, the schema type, the control, the default, the range, a validation
message, the unit, the documented enumeration values, the description, the apply mode, the audience, the stability,
the release in which the key appeared and any deprecation. The group is the first segment of the key, so grouping
follows the key namespaces.

| Schema type | Control |
| --- | --- |
| `boolean` | switch |
| `enum` | select, with the value descriptions as titles |
| `integer`, `duration`, `byte_size`, `double` with a range spanning at most 10,000 | slider with a number box |
| any other number | number box |
| `string` with format `rgb_hex` | colour picker |
| `string_list` | comma-separated text box |
| any other `string` | text box |

The validation message comes from the schema range: `<key> must be between <minimum> and <maximum> <unit>.` The
bounds in a descriptor are clamped to the JavaScript safe integer range, because the SDK refuses larger integers; the
message keeps the schema numbers.

## Model

`SettingsModel` in `web/settings_panel.mjs` holds the values and has no dependency on the document, so Node.js tests
it directly. It validates every input against its descriptor. An invalid input keeps the previous value, records the
message, and sends nothing to the player. A valid input is stored and then delivered by the apply mode of the key:

- `live` keys are sent to the attached player at once with `setSetting`. The model does not assume the player has
  applied the value when the call is made. The status of the key becomes `applied` only after `setSetting` has
  settled, and listeners are notified asynchronously, so the panel shows the new state when the owning sequence has
  delivered it. A player that throws leaves the key `rejected` with its message.
- `next_load` and `restart` keys are stored and marked `pending_next_load` or `pending_restart`. `applyTo(player)`
  sends the stored values that apply on the next load; `applyTo(player, { restart: true })` also sends the restart
  keys, for a freshly created player. Call it before `load`.

`reset(key)` and `resetAll()` restore defaults and deliver them by the same rule, so a live player returns to its
defaults without a reload.

### Persistence and permalinks

Only values that differ from their default are stored. They persist in `localStorage` under `lux.settings` as
`{ "version": 1, "values": { "<key>": <value> } }` and appear in a permalink as parameters of the URL fragment named
`set.<key>`, for example `#set.abr.enabled=false`. `permalink(href)` builds the link. When the page opens, stored
values load first and permalink values override them. A value that is unknown, malformed or out of range is ignored,
so an old link cannot put the panel in an invalid state. A storage that refuses writes sets `persistenceError`
and the panel keeps working.

## Rendering

`renderSettingsPanel(model, container)` builds one fieldset per group and one row per key. A row has a label with the
key, the control, the unit, a badge naming the apply mode, a status, a reset button, the schema description, and a
message region that announces a validation error. The row and its controls carry `data-key`, `data-control`,
`data-apply` and `data-state` attributes for styling and tests. The panel has no styles of its own; the demo
supplies them.

## Tests

- `web/settings_panel.test.mjs` runs in CTest as `web_settings_panel_test`. It covers validation by type and range
  for every generated key, live delivery, asynchronous notification, deferred keys, rejection by the player, reset,
  persistence, permalinks, and precedence.
- `tools/settings/test_generate.py` renders the fixture schema in `tools/settings/fixtures/panel` and checks that the
  generated panel contains each fixture key with the right control, range and apply mode, omits the key that is not
  available on web, and that Node.js validates a fixture key with the schema message.
- `tools/site/scripts/settings-panel.browser.test.mjs` drives the rendered panel in headless Chromium: controls by
  type, absent keys, live toggles, deferred keys, range messages, slider and number box, reset, reload persistence, and
  permalinks. The CI web job runs it.
- `tools/web/types` compiles a consumer of the model declarations in `web/settings_panel.d.mts`.

## Not yet covered

The demo page that mounts the panel, the live token playground and the cross-browser runs are tracked under #157,
#158 and #156.
