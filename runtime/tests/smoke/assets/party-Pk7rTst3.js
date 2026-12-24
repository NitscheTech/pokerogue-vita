// SPDX-License-Identifier: AGPL-3.0-only
// PartyUiHandler.processModifierTransferModeUpDownInput (src/ui/handlers/party-ui-handler.ts, Pagefault
// Games) as its bundler emits it, for the smoke test of src/gamefix.c. X (the party UI modes) is a
// parameter; updateOptions and moveOptionCursor are the test's. makeParty2: the game of 2026-12-19
// (no result variable).
export function makeParty(X){return class{processModifierTransferModeUpDownInput(e){let t=!1,n=this.options[this.optionsCursor];return this.partyUiMode===X.MODIFIER_TRANSFER&&(n!==4e3&&(this.transferQuantities[n]=this.transferQuantitiesMax[n]),this.updateOptions()),t=this.moveOptionCursor(e),t}}}
export function makeParty2(X){return class{processModifierTransferModeUpDownInput(e){let t=this.options[this.optionsCursor];return this.partyUiMode===X.MODIFIER_TRANSFER&&(t!==4e3&&(this.transferQuantities[t]=this.transferQuantitiesMax[t]),this.updateOptions()),this.moveOptionCursor(e)}}}
