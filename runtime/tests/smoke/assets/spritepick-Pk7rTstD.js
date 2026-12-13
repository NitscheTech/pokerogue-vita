// SPDX-License-Identifier: AGPL-3.0-only
// The starter select screen's updateSprite (src/ui/handlers/starter-select-ui-handler.ts) and the egg
// hatch summary's displayPokemon (src/ui/containers/pokemon-hatch-info-container.ts, Pagefault Games)
// as their bundler emits them (game of 2026-12-13), for the smoke test of src/gamefix.c's "starter
// sprite from the latest request only" and "hatch summary sprite from the latest request only". The
// sprite, the species registry (E) and the sprite submitter (O) are parameters.
export function makeHandler(O){return class StarterSelectUiHandler{constructor(e){this.pokemonSprite=e,this.statsMode=!1}updateSprite(e,t,m,v,y){e.loadAssets(t,m,v,y).then(()=>{this.pokemonSprite.play(e.getSpriteKey(t,m,v,y)).setRenderNodeData(O.spriteSubmitter,`shiny`,v).setRenderNodeData(O.spriteSubmitter,`variant`,y).setRenderNodeData(O.spriteSubmitter,`spriteKey`,e.getSpriteKey(t,m,v,y)).setVisible(!this.statsMode)})}}}
export function makeHatchInfo(O,E){return class PokemonHatchInfoContainer{constructor(e){this.currentPokemonSprite=e}displayPokemon(e){let t=e.species,m=e.gender===1,v=e.formIndex,y=e.shiny,x=e.variant;this.currentPokemonSprite.setVisible(!1),t.loadAssets(m,v,y,x).then(()=>{E.getPokemonSpeciesForm(t.speciesId,e.formIndex).cry(),this.currentPokemonSprite.play(t.getSpriteKey(m,v,y,x)).setRenderNodeData(O.spriteSubmitter,`shiny`,y).setRenderNodeData(O.spriteSubmitter,`variant`,x).setRenderNodeData(O.spriteSubmitter,`spriteKey`,t.getSpriteKey(m,v,y,x)).setVisible(!0)})}}}
