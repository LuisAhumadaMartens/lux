# ``LuxConsumer/LuxPlayer/themeReport``

The report of the player's latest theme registration or selection, or `nil` before the first one.

A selection happens when the player UI is created and whenever `ui.theme.id`, `ui.theme.options` or
`ui.theme.signature` changes while the player has a UI. The report is updated before the call that changed the
setting returns.
