// SPDX-License-Identifier: AGPL-3.0-only
// Rewrites of PokeRogue's own code that give the same results with less work, applied to a chunk's
// source before it is compiled (js_host.c's loader and precompile.c's workers), the way js/webgl.js
// rewrites the game's shaders. Each rewrite is an exact piece of the minified bundle with the
// variable names left open (@1..@9 and @A..@Z stand for an identifier; a repeated one is the same
// name; different ones may be the same name too, as a minifier reuses short names). If the
// game changes that code, nothing matches and its own code runs; the log then has a "[gamefix] WARNING"
// line for that rule when its chunk is compiled. config.txt gamefix=0 turns them off.
//
// sprite colours: PokeRogue's sprite pipeline (src/pipelines/sprite.ts) builds four 128-value colour
// arrays per Pokémon sprite per frame with 128 `arr.splice(arr.length, 0, ...four)` calls. For a
// sprite that isn't shiny (onBatch) or has no fusion colours (onBind) every value is 0, and the
// arrays only reach the GPU through `arr.flat()` (a copy). Those cases now take a shared array of
// 128 zeros (globalThis.__pkrZero128, js/core.js) instead of the loop. For a shiny sprite (onBatch)
// the arrays come from the variant colour cache's entry, a JSON object the game replaces but never
// changes (src/sprites/variant.ts), parsing 64 hex colours on the way: they are kept per entry
// (globalThis.__pkrMemo, a WeakMap) and built once. The arrays are only ever read, so sharing them
// is safe. On the Vita the pipeline's methods were ~37% of a battle frame's JS (0.78, log108; a
// shiny Pokémon was on the field). Since 0.90 the arrays go to the uniform setters without the
// flat() copy (they are flat already: numbers spread in by splice). Phaser skips a uniform write
// when it gets the same array as last time, so the shared ones (zeros, a shiny's kept colours) are
// uploaded once instead of four 128-value uploads per Pokémon sprite per frame.
//
// arena uniforms once per frame: after the tints above, FieldSpritePipeline.onBind still makes nine
// uniform calls per sprite, most of them writing what the previous sprite wrote. A bind in the same
// frame, on the same shader, with the same sprite values (ignoreTimeTint, terrainColorRatio, time)
// as the pipeline's previous bind now returns before them: each would have found its uniform
// already holding that value (Phaser compares) and done nothing. (0.89, log140: ~3% of a Temple
// battle frame's JS in that method's own code.) A bind that does set them flushes the sprites
// batched so far first (1.0.6), which is what the next rule needs.
//
// arena sprites drawn together: FieldSpritePipeline.onBatch flushes after every sprite, so that the
// next sprite's uniforms can't reach it: the arena's backdrop, its ground layers and the trainers
// were a draw call each (5 in a Temple battle, 4 of them with the same uniforms). The field pipeline
// now leaves its sprites batched; a bind with other values flushes them first (above), and so does
// Phaser when another pipeline takes over or the frame ends. Only the "FieldSprite" pipeline itself:
// PokeRogue's Pokémon pipeline extends it, sets per-sprite uniforms after super.onBind and calls this
// onBatch, so it keeps a flush per sprite. Without the rule above (no __pkrS) it flushes as before.
//
// item list cursor without a rebuild: in the party screen's item transfer ("move items"), each up or
// down press first set the item's quantity back to its maximum and rebuilt the whole option window
// (every option's BBCodeText destroyed and made again, the held items looked up again), then moved
// the cursor: ~400 ms a press on the Vita late in a run (log189, 39-45 items). The rebuild now
// happens only when that quantity actually changes (it was lowered with left/right); otherwise the
// window it would build is the one already there. Scrolling still rebuilds (setOptionsCursor).
//
// a reset destroys the old battle: BattleScene.reset (back to the title: each battle retry, a run's
// end) ends with this.children.removeAll(true) and launchBattle(), which makes the field, arena,
// trays, bars and UI anew. On Phaser's display list removeAll's argument skips the removal callbacks
// rather than destroying, so the old battle's objects all stayed alive, their sprites still updated
// every frame and their texts' textures kept: per retry +35 updated objects, +43 textures, ~1.3 MB
// (desktop, fixtures/run-wave199.json); log207 ran out of memory at wave 200 after a session of
// retries. js/core.js __pkrDestroyAll destroys them first.
//
// time-of-day widget unsubscribes when destroyed: TimeOfDayWidget listens to the game's
// onEncounterPhase event and never stops (no destroy of its own), so an old battle's widget, destroyed
// by the rule above, still had its icons tweened at every encounter: "Supplied items must be elements
// of the same array" (log212). It now stops listening when destroyed (and then does what
// Container.preDestroy does, as before).
//
// hatched Pokemon build their battle info on use: each egg hatched makes a full PlayerPokemon, whose
// init() builds its battle info box (name, level, HP bar, stat panel: ~40 objects) and puts it in the
// field UI; the hatch and its summary never show it and the Pokemon is destroyed after. That was 89%
// of a hatch (log212: a big one, skip chosen, 21 s on the Vita; desktop 425 of 476 ms for 40 eggs).
// The egg's generatePlayerPokemon now runs under js/core.js __pkrHatch, and init() asks
// __pkrInfoInit first: while hatching, battleInfo is built on first use (as init builds it), and a
// Pokemon destroyed without it never builds it.
//
// a trainer's party builds battle info on use: BattleScene.addEnemyPokemon ends with the new
// Pokemon's init(), which builds its info box; for a trainer's Pokemon (trainerSlot set) it now runs
// under js/core.js __pkrEnemyInit, and Pokemon.updateInfo has nothing to do while the box waits
// (__pkrInfoWaits). See core.js for the measurements and how the box is brought up to date.
//
// item bar icons kept: ModifierBar.updateModifiers (the item bars at the top of the battle) destroyed
// every icon and made all of them again whenever an item changed: ~46 icons late in a run, each a
// container with the item's sprite, its counts and its holder's Pokemon icon, ~250 ms on the Vita
// and several times a turn (log209). js/core.js __pkrModBarBegin/Icon/End keep the icon of an item
// whose drawn state is unchanged and make the others with the game's getIcon(); the rest of the method
// (order, overflow, positions, hit areas, tooltips) runs as before.
//
// system save parsed with fewer calls: GameData.parseSystemData reads the system save (dex, starters,
// eggs, stats; 220-250 KB late in a run) with JSON.parse and a reviver that the engine calls for every
// one of its ~21,000 members: 650-900 ms on the Vita, at the title, each Continue or battle retry and
// the egg gacha (log203: 6.7 s). The reviver only changes gameStats, eggs, ribbons (made into the
// game's objects) and the *Attr members but three (BigInt(value ?? 0)); for every other member it
// returns the value as it is. js/core.js __pkrParseSome parses natively and walks the result the same
// way (src/js_host.c parseRevived), calling the reviver only for the first three and doing its BigInt
// rule itself (which this exact text fixes): 6.5 instead of 11.7 ms on the desktop.
//
// saves written with fewer calls: a save writes the system data (220-250 KB) with JSON.stringify and a
// replacer the engine calls for every one of its ~23,000 members, though it only changes the ~2,000
// BigInts; then the session data; then both again, with the same replacer, for the upload
// (PokerogueSavedataApi.updateAll): ~300 of a save's ~540 ms on the Vita (log338). js/core.js
// __pkrSaveJSON writes the text natively (src/js_host.c saveJSON, the replacer's rule built in, which
// this exact text fixes) and makes the upload's from the two texts just written.
//
// party slots kept: the party screen makes its six slots (~100 objects, 33 of them texts) anew every
// time it opens and destroys them when it closes: ~285 ms an opening on the Vita, 14 in ten minutes
// (log338). js/core.js __pkrPartyKeep puts the slots aside instead, and __pkrPartySlot gives one back
// when everything its setup() shows is unchanged (and nothing the screen did to it is left), else
// has the game make it. That needs setup() and BattleScene.addPokemonIcon to be the code whose inputs
// it compares: the guards.
//
// party names measured with their own text: a slot makes a text to shorten the name to the slot's
// width, destroys it and makes the same text again to show it. The first one is shown now.
//
// shop's TM lists worked out once: opening the reward shop (SelectModifierPhase.start) works out the
// weight of every item in the pool, then picks the offered ones; each common, great and ultra TM entry
// asks every party member for its compatible TMs (learnset, evolution and relearner moves sorted and
// filtered), 6 Pokemon x 4-6 times: 43% of that work on the desktop. Nothing changes a Pokemon in
// between, so within that one call js/core.js __pkrShop keeps each answer (a copy is given out).
//
// enemy move choice remembers what it asks again: EnemyPokemon.getNextMove (the AI of wild and
// trainer Pokemon) weighs every usable move against every target with the game's damage formula,
// simulated (a possible KO, then a score per move and target). Each estimate applies the ability
// hooks on the field (applyAbAttrs: canApplyAbility, getAbility, getPassiveAbility and hasPassive for
// each Pokemon, ability and passive) and puts the field in speed order (inSpeedOrder: a priority queue
// that shuffles and sorts again at each pop, every comparison working out both speeds). In a double
// battle that was ~1,150 canApplyAbility calls and ~60 speed computations per choice: ~31 ms for
// two enemies on the desktop, 1.1 s frames on the Vita (log215). A simulated choice changes nothing
// those read (abilities, HP, tags, stat stages, the turn and wave seeds), so within one getNextMove
// (js/core.js __pkrAIChoice) the four ability methods remember their answer per Pokemon (they are
// swapped in on Pokemon's prototype for the choice and put back after, so the rest of the game
// calls the originals), and sortInSpeedOrder its order per list of Pokemon (js/core.js
// __pkrSpeedOrder; the shuffle in it is seeded from the turn and the wave and puts the random
// state back). Outside a choice sortInSpeedOrder runs as before.
//
// speed order sorts with each speed once: sortBySpeed's comparator works out both Pokemon's speed
// (getEffectiveStat, with every stat and ability hook) for each comparison; js/core.js __pkrSpeedSort
// computes each once per sort (once per enemy move choice inside one) and sorts with the same
// comparisons. The speed sort runs at each turn's start and in many ability and move checks.
//
// starter tooltips replaced, not added: the starter select screen's summary (StarterSummary) gives its
// ability and passive texts a pointerover and a pointerout listener (the tooltips) each time the
// cursor reaches a caught species, and before that takes the old pointerover off but not the
// pointerout; its candy container (and the Pokedex page's) adds both and takes neither off. After
// many cursor moves (log225: 16 minutes in that screen) each holds hundreds of listeners and
// closures, and a touch there runs all of them. The old pair now goes before the new one is added:
// one pointerover and one pointerout, as the code means (nothing else listens to these objects).
//
// starter icons kept, not remade: the starter select screen refreshes its 81 slots (updateScroll) on
// every filter change and scroll, and each slot's setSpecies destroyed its icon sprite and made a new
// one: 12.8 of a filter change's 30.7 ms on the desktop with ~570 starters caught (about 1 s on the
// Vita). js/core.js __pkrStarterIcon takes the slot's icon out of it, stops its tweens, drops it from
// its screen's icon animation helper, and sets it as a new sprite would be (position, scale, origin,
// alpha, visible, angle, flip, depth, texture, frame, tint); the game's code then adds it back and
// sets the rest as before. The helper re-adds it and the upgrade animation makes its tweens again, as
// for a new icon; the old code left the old icon's tweens running on a destroyed sprite. The icon stays
// in the slot when only the badges the code then brings to the top (label, shiny icons, hidden ability,
// favorite, classic win, candy upgrade: the list this rule's text names) follow it there: taken out
// and added back it would end in the same place, before them.
//
// starter slots from one starter list: the starter select screen's setup (after every game reset:
// a new run rebuilds the UI) creates its 81 slots with `getAllStarters()[i]`, and each call goes
// through all ~1300 species to list the starters again: 4.7 s of an 11 s frame on the Vita (0.89,
// log141). The list is now made once for the loop; nothing in it changes the species data.
//
// starter filters read once per filtering: StarterSelectUiHandler.filterStarters runs its filter over
// every starter and reads the filter bar ten times per starter (getVals: the dropdown's options
// filtered and mapped into a new array each time); ~0.65 of the 0.94 s each filter change took on
// the Vita (log141). Within one filtering the filter bar doesn't change and the arrays are only read
// (includes, some), so filterStarters now runs the original (as pkrFilterStarters) with getVals
// remembering each result for that run, and puts getVals back afterwards.
//
// icon loops: destroyed icons dropped, hidden ones left: PokemonIconAnimHelper (party screen) keeps every icon
// added to it, and the party screen destroys its slots (clearPartySlots) without taking their icons
// out, so each opening adds the party's icons again; two endless tweens set the y of all of them
// (every 200 ms, and every frame of a jump). In a long session that was hundreds of destroyed sprites
// per frame. The two loops now go to js/core.js's __pkrIconSync, which drops an icon whose sprite
// was destroyed (no scene) and leaves one that isn't drawn (hidden) until it is shown again (0.94:
// the starter select screen's ~90 icons were moved all run long behind the battle).
//
// arena tints per frame (Phaser 4): the same work in the game's Phaser 4 code (src/render-nodes,
// 2026-12): FieldSpriteBatchHandler.setupUniforms runs for every field sprite (one per batch) and,
// through super, every Pokémon sprite, and works out the arena's override, day, dusk, night and
// terrain colours (five new arrays, isOutside three times) each time. They are kept on the handler for
// the frame (game.loop.frame) and the arena, computed in the same order; the same arrays passed again
// let Phaser's uniform setter skip the writes. (The kept values go in the method's parameter, which
// its own code doesn't read after super.) 1.1.23's battle frames on the
// console (log316): ~10% of the JS in that method, isOutside, map and setUniform.
//
// arena tints per frame: FieldSpritePipeline.onBind (every field and Pokémon sprite) works out the
// arena's day, dusk, night, override and terrain colours (five new arrays, `isOutside` three times)
// for each sprite, though they only change between frames (game logic runs in Phaser's update, the
// binds in its render). They are kept on the pipeline for the frame (game.loop.frame), computed in
// the same order; the same arrays passed again also let Phaser skip the repeated uniform writes
// (its WebGLShader compares the value with the last one). 0.81's battle frames (log111): ~12% of
// the frame's JS in that method, isOutside and map.

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "host.h"

typedef struct {
    const char *name, *find, *replace;
    const char *before; // must also occur, with the same names, in the 800 bytes before the match
    const char *marker; // a chunk without this text is skipped quickly
    int max;            // matches to rewrite (0: one; a second copy would be a different game build)
    const char *chunk;  // the chunk it is for ("battle-scene" for assets/battle-scene-HASH.js): when that
                        // chunk is compiled without it, the log says so (the game changed that code)
    const char *guard_to; // with guard: the code from the match to this text must be the code the rule was
    uint32_t guard;       // written for (guard_hash), though the rule doesn't rewrite it
    bool old;             // for the Phaser 3 game: its marker missing from the chunk is no news
} fix;

static const fix FIXES[] = {
    // Phaser 4 (the game since 2026-12) is bundled into the game's common chunk and, unlike the
    // Phaser 3 build, never put on window: the runtime's Phaser setup (js/bootstrap.js onPhaser:
    // finding the renderer for sprite unloading, tween steps, timer cleanup...) never ran. Its
    // namespace object, assigned to globalThis.Phaser here, triggers it as window.Phaser did.
    {"Phaser reachable as window.Phaser",
     "@1={Actions:@2,Animations:@3,BlendModes:@4,",
     "@1=globalThis.Phaser={Actions:@2,Animations:@3,BlendModes:@4,",
     NULL, "{Actions:", 0, "common"},
    {"sprite colours (not shiny)",
     "else for(let @1=0;@1<32;@1++)@2.splice(@2.length,0,...@3),@4.splice(@4.length,0,...@3);"
     "this.set4fv(`baseVariantColors`,@2.flat()).set4fv(`variantColors`,@4.flat())",
     "else @2=@4=globalThis.__pkrZero128;"
     "this.set4fv(`baseVariantColors`,@2).set4fv(`variantColors`,@4)",
     "@3=[0,0,0,0],@2=[],@4=[];", "set4fv(`baseVariantColors`", 0, "battle-scene", .old = true},
    {"sprite colours (no fusion)",
     "@1=[0,0,0,0],@2=[],@3=[];for(let @4=0;@4<32;@4++)@2.splice(@2.length,0,...@4<@5.length?@5[@4].map(@6=>@6/255):@1),"
     "@3.splice(@3.length,0,...@4<@7.length?@7[@4]:@1);"
     "this.set4fv(`spriteColors`,@2.flat()).set4iv(`fusionSpriteColors`,@3.flat())",
     "@1=[0,0,0,0],@2=[],@3=[];if(@5.length===0&&@7.length===0)@2=@3=globalThis.__pkrZero128;"
     "else for(let @4=0;@4<32;@4++)@2.splice(@2.length,0,...@4<@5.length?@5[@4].map(@6=>@6/255):@1),"
     "@3.splice(@3.length,0,...@4<@7.length?@7[@4]:@1);"
     "this.set4fv(`spriteColors`,@2).set4iv(`fusionSpriteColors`,@3)",
     NULL, "set4fv(`baseVariantColors`", 0, "battle-scene", .old = true},
    {"shiny colours kept",
     "&&Object.hasOwn(@1,@2)){let @3=Object.keys(@1[@2]);for(let @4=0;@4<32;@4++)if(@4<@3.length){"
     "let @5=Array.from(Object.values(@6(@3[@4]))),@7=Array.from(Object.values(@6(@1[@2][@3[@4]])));"
     "@8.splice(@8.length,0,...@5.map(@A=>@A/255)),@9.splice(@9.length,0,...@7.map(@B=>@B/255))}"
     "else @8.splice(@8.length,0,...@C),@9.splice(@9.length,0,...@C)}else ",
     "&&Object.hasOwn(@1,@2)){let pkrK=@1[@2],pkrC=typeof pkrK===`object`&&pkrK?globalThis.__pkrMemo.get(pkrK):void 0;"
     "if(pkrC)@8=pkrC[0],@9=pkrC[1];else{let @3=Object.keys(@1[@2]);for(let @4=0;@4<32;@4++)if(@4<@3.length){"
     "let @5=Array.from(Object.values(@6(@3[@4]))),@7=Array.from(Object.values(@6(@1[@2][@3[@4]])));"
     "@8.splice(@8.length,0,...@5.map(@A=>@A/255)),@9.splice(@9.length,0,...@7.map(@B=>@B/255))}"
     "else @8.splice(@8.length,0,...@C),@9.splice(@9.length,0,...@C);"
     "typeof pkrK===`object`&&pkrK&&globalThis.__pkrMemo.set(pkrK,[@8,@9])}}else ",
     "@C=[0,0,0,0],@8=[],@9=[];", "set4fv(`baseVariantColors`", 0, "battle-scene", .old = true},
    {"arena tints per frame",
     ".setBoolean(`isOutside`,@1.arena.isOutside()).set3fv(`overrideTint`,@2().map(@3=>@3/255))"
     ".set3fv(`dayTint`,@1.arena.getDayTint().map(@4=>@4/255)).set3fv(`duskTint`,@1.arena.getDuskTint().map(@5=>@5/255))"
     ".set3fv(`nightTint`,@1.arena.getNightTint().map(@6=>@6/255)).set3fv(`terrainColor`,@7(@1.arena.terrainType).map(@8=>@8/255))",
     ".setBoolean(`isOutside`,(this.__pkrT&&this.__pkrT.f===this.game.loop.frame?this.__pkrT:(this.__pkrT={f:this.game.loop.frame,"
     "o:@1.arena.isOutside(),ot:@2().map(@3=>@3/255),d:@1.arena.getDayTint().map(@4=>@4/255),"
     "du:@1.arena.getDuskTint().map(@5=>@5/255),n:@1.arena.getNightTint().map(@6=>@6/255),"
     "tc:@7(@1.arena.terrainType).map(@8=>@8/255)})).o).set3fv(`overrideTint`,this.__pkrT.ot)"
     ".set3fv(`dayTint`,this.__pkrT.d).set3fv(`duskTint`,this.__pkrT.du).set3fv(`nightTint`,this.__pkrT.n)"
     ".set3fv(`terrainColor`,this.__pkrT.tc)",
     NULL, "set1f(`terrainColorRatio`", 0, "battle-scene", .old = true},
    {"arena tints per frame (Phaser 4)",
     "setupUniforms(@1){super.setupUniforms(@1);let @2=this.programManager,@3=@4.arena;"
     "@2.setUniform(`ignoreTimeTint`,this.current.ignoreTimeTint),@2.setUniform(`terrainColorRatio`,this.current.terrainColorRatio);"
     "let @5=@4.currentBattle?.waveIndex?(@4.currentBattle.waveIndex+@4.waveCycleOffset)%40/40:@6();@2.setUniform(`time`,@5),"
     "@2.setUniform(`isOutside`,@3?.isOutside()??!1),@2.setUniform(`overrideTint`,@7(@8())),"
     "@2.setUniform(`dayTint`,@7(@3.getDayTint())),@2.setUniform(`duskTint`,@7(@3.getDuskTint())),"
     "@2.setUniform(`nightTint`,@7(@3.getNightTint())),@2.setUniform(`terrainColor`,@7(@9(@3.terrainType)))}",
     "setupUniforms(@1){super.setupUniforms(@1);let @2=this.programManager,@3=@4.arena;"
     "@2.setUniform(`ignoreTimeTint`,this.current.ignoreTimeTint),@2.setUniform(`terrainColorRatio`,this.current.terrainColorRatio);"
     "let @5=@4.currentBattle?.waveIndex?(@4.currentBattle.waveIndex+@4.waveCycleOffset)%40/40:@6();@2.setUniform(`time`,@5);"
     "@1=this.__pkrT;(!@1||@1.f!==@4.game.loop.frame||@1.a!==@3)&&(@1=this.__pkrT={f:@4.game.loop.frame,a:@3,"
     "o:@3?.isOutside()??!1,ot:@7(@8()),d:@7(@3.getDayTint()),du:@7(@3.getDuskTint()),n:@7(@3.getNightTint()),"
     "tc:@7(@9(@3.terrainType))}),@2.setUniform(`isOutside`,@1.o),@2.setUniform(`overrideTint`,@1.ot),"
     "@2.setUniform(`dayTint`,@1.d),@2.setUniform(`duskTint`,@1.du),"
     "@2.setUniform(`nightTint`,@1.n),@2.setUniform(`terrainColor`,@1.tc)}",
     NULL, "FieldSpriteBatchHandler", 0, "battle-scene"},
    {"arena uniforms once per frame",
     "let @1=@2.pipelineData,@3=!!@1.ignoreTimeTint,@4=@1.terrainColorRatio??0,"
     "@5=@6.currentBattle?.waveIndex?(@6.currentBattle.waveIndex+@6.waveCycleOffset)%40/40:@7();this.set1f(`time`,@5)",
     "let @1=@2.pipelineData,@3=!!@1.ignoreTimeTint,@4=@1.terrainColorRatio??0,"
     "@5=@6.currentBattle?.waveIndex?(@6.currentBattle.waveIndex+@6.waveCycleOffset)%40/40:@7(),"
     "pkrS=this.__pkrS,pkrF=this.game.loop.frame;"
     "if(pkrS&&pkrS.f===pkrF&&pkrS.s===this.currentShader&&pkrS.m===@3&&pkrS.v===@4&&pkrS.y===@5)return;"
     "this.flush();this.__pkrS={f:pkrF,s:this.currentShader,m:@3,v:@4,y:@5};this.set1f(`time`,@5)",
     NULL, "set1f(`terrainColorRatio`", 0, "battle-scene", .old = true},
    {"arena sprites drawn together",
     ".set1f(`terrainColorRatio`,@1)}onBatch(@2){@2&&this.flush()}",
     ".set1f(`terrainColorRatio`,@1)}onBatch(@2){@2&&!(this.__pkrS&&this.name===`FieldSprite`)&&this.flush()}",
     NULL, "set1f(`terrainColorRatio`", 0, "battle-scene", .old = true},
    {"item list cursor without a rebuild",
     "processModifierTransferModeUpDownInput(@1){let @2=!1,@3=this.options[this.optionsCursor];"
     "return this.partyUiMode===@4.MODIFIER_TRANSFER&&(@3!==4e3&&(this.transferQuantities[@3]=this.transferQuantitiesMax[@3]),"
     "this.updateOptions()),@2=this.moveOptionCursor(@1),@2}",
     "processModifierTransferModeUpDownInput(@1){let @2=!1,@3=this.options[this.optionsCursor];"
     "return this.partyUiMode===@4.MODIFIER_TRANSFER&&@3!==4e3&&this.transferQuantities[@3]!==this.transferQuantitiesMax[@3]&&"
     "(this.transferQuantities[@3]=this.transferQuantitiesMax[@3],this.updateOptions()),@2=this.moveOptionCursor(@1),@2}",
     NULL, "processModifierTransferModeUpDownInput", 0, "loading-scene"},
    // The same in the game of 2026-12-19 (no result variable). A rule with another's name is the
    // other form of that rule: either one applied is enough.
    {"item list cursor without a rebuild",
     "processModifierTransferModeUpDownInput(@1){let @3=this.options[this.optionsCursor];"
     "return this.partyUiMode===@4.MODIFIER_TRANSFER&&(@3!==4e3&&(this.transferQuantities[@3]=this.transferQuantitiesMax[@3]),"
     "this.updateOptions()),this.moveOptionCursor(@1)}",
     "processModifierTransferModeUpDownInput(@1){let @3=this.options[this.optionsCursor];"
     "return this.partyUiMode===@4.MODIFIER_TRANSFER&&@3!==4e3&&this.transferQuantities[@3]!==this.transferQuantitiesMax[@3]&&"
     "(this.transferQuantities[@3]=this.transferQuantitiesMax[@3],this.updateOptions()),this.moveOptionCursor(@1)}",
     NULL, "processModifierTransferModeUpDownInput", 0, "loading-scene"},
    {"a reset destroys the old battle",
     "this.children.removeAll(!0),this.game.domContainer.innerHTML=``,this.launchBattle()",
     "globalThis.__pkrDestroyAll(this.children),this.game.domContainer.innerHTML=``,this.launchBattle()",
     NULL, "launchBattle", 0, "battle-scene"},
    {"time-of-day widget unsubscribes when destroyed",
     "this.add(this.timeOfDayIcons),@1.eventTarget.addEventListener(`onEncounterPhase`,this.onEncounterPhaseEvent))}getBackTweens(){",
     "this.add(this.timeOfDayIcons),@1.eventTarget.addEventListener(`onEncounterPhase`,this.onEncounterPhaseEvent))}"
     "preDestroy(){@1.eventTarget.removeEventListener(`onEncounterPhase`,this.onEncounterPhaseEvent),super.preDestroy()}getBackTweens(){",
     NULL, "TimeOfDayWidget", 0, "battle-scene"},
    {"hatched Pokemon build their battle info on use (hatch)",
     "generatePlayerPokemon(){",
     "generatePlayerPokemon(){return globalThis.__pkrHatch(()=>this.__pkrGenPlayer())}__pkrGenPlayer(){",
     NULL, "generatePlayerPokemonHelper", 0, "egg"},
    {"hatched Pokemon build their battle info on use (init)",
     "this.initBattleInfo(),@1.fieldUI.addAt(this.battleInfo,0);let getSprite=",
     "globalThis.__pkrInfoInit(this,@1.fieldUI)||(this.initBattleInfo(),@1.fieldUI.addAt(this.battleInfo,0));let getSprite=",
     NULL, "initBattleInfo", 0, "loading-scene"},
    {"a trainer's party builds battle info on use (init)",
     "@1.init(),@1}removePokemonFromPlayerParty(",
     "globalThis.__pkrEnemyInit(@1),@1}removePokemonFromPlayerParty(",
     NULL, "removePokemonFromPlayerParty", 0, "battle-scene"},
    {"a trainer's party builds battle info on use (update)",
     "updateInfo(@1){return this.battleInfo.updateInfo(this,@1)}toggleStats(",
     "updateInfo(@1){return globalThis.__pkrInfoWaits(this)?Promise.resolve():this.battleInfo.updateInfo(this,@1)}toggleStats(",
     NULL, "toggleStats", 0, "loading-scene"},
    {"item bar icons kept",
     "updateModifiers(@1,@2=!1){this.removeAll(!0);let @3=@1.filter(@1=>@1.isIconVisible()),@4=@3.filt"
     "er(@1=>!@1.pokemonId).sort(modifierSortFunc),@5=@3.filter(@1=>@1.pokemonId).sort(modifierSortFun"
     "c),@6=@2?@4:@4.concat(@5);@6.forEach((@1,@2)=>{let @3=@1.getIcon();@2>=@7&&@3.setVisible(!1),thi"
     "s.add(@3),this.setModifierIconPosition(@3,@6.length),@3.setInteractive(new @9.Geom.Rectangle"
     "(0,0,32,24),@9.Geom.Rectangle.Contains),@3.on(`pointerover`,()=>{@8.ui.showTooltip(@1.type.n"
     "ame,@1.type.getDescription()),this.modifierCache&&this.modifierCache.length>@7&&this.updateModif"
     "ierOverflowVisibility(!0)}),@3.on(`pointerout`,()=>{@8.ui.hideTooltip(),this.modifierCache&&this"
     ".modifierCache.length>@7&&this.updateModifierOverflowVisibility(!1)})});for(let @1 of this.getAl"
     "l())this.sendToBack(@1);this.modifierCache=@1}updateModifierOverflowVisibility(",
     "updateModifiers(@1,@2=!1){globalThis.__pkrModBarBegin(this);let @3=@1.filter(@1=>@1.isIconVisibl"
     "e()),@4=@3.filter(@1=>!@1.pokemonId).sort(modifierSortFunc),@5=@3.filter(@1=>@1.pokemonId).sort("
     "modifierSortFunc),@6=@2?@4:@4.concat(@5);@6.forEach((@1,@2)=>{let @3=globalThis.__pkrModBarIcon("
     "this,@1);@2>=@7&&@3.setVisible(!1),this.add(@3),this.setModifierIconPosition(@3,@6.length),@3.se"
     "tInteractive(new @9.Geom.Rectangle(0,0,32,24),@9.Geom.Rectangle.Contains),@3.on(`pointer"
     "over`,()=>{@8.ui.showTooltip(@1.type.name,@1.type.getDescription()),this.modifierCache&&this.mod"
     "ifierCache.length>@7&&this.updateModifierOverflowVisibility(!0)}),@3.on(`pointerout`,()=>{@8.ui."
     "hideTooltip(),this.modifierCache&&this.modifierCache.length>@7&&this.updateModifierOverflowVisib"
     "ility(!1)})});for(let @1 of this.getAll())this.sendToBack(@1);globalThis.__pkrModBarEnd(this),th"
     "is.modifierCache=@1}updateModifierOverflowVisibility(",
     NULL, "updateModifierOverflowVisibility", 0, "loading-scene"},
    {"system save parsed with fewer calls",
     "JSON.parse(@7,(@1,@2)=>{if(@1===`gameStats`)return new @3(@2);if(@1===`eggs`){let @1=[];@2===null&&(@2=[]);"
     "for(let @4 of @2)@1.push(new @5(@4));return @1}return @1===`ribbons`?@6.fromJSON(@2):@1.endsWith(`Attr`)&&"
     "![`natureAttr`,`abilityAttr`,`passiveAttr`].includes(@1)?BigInt(@2??0):@2})",
     "globalThis.__pkrParseSome(@7,(@1,@2)=>{if(@1===`gameStats`)return new @3(@2);if(@1===`eggs`){let @1=[];@2===null&&(@2=[]);"
     "for(let @4 of @2)@1.push(new @5(@4));return @1}return @1===`ribbons`?@6.fromJSON(@2):@1.endsWith(`Attr`)&&"
     "![`natureAttr`,`abilityAttr`,`passiveAttr`].includes(@1)?BigInt(@2??0):@2},"
     "[`gameStats`,`eggs`,`ribbons`],`Attr`,[`natureAttr`,`abilityAttr`,`passiveAttr`])",
     NULL, "parseSystemData", 0, "battle-scene"},
    // (before the next rule, which would match it too: a missing upload rule then shows in the log)
    {"saves written with fewer calls (upload)",
     "async updateAll(@1){try{let @2=JSON.stringify(@1,(@3,@4)=>typeof @4==`bigint`?@4<=0x80000000?Number(@4):@4.toString():@4);",
     "async updateAll(@1){try{let @2=globalThis.__pkrSaveJSON(@1,(@3,@4)=>typeof @4==`bigint`?@4<=0x80000000?Number(@4):@4.toString():@4);",
     NULL, "async updateAll(", 0, "common"},
    {"saves written with fewer calls",
     "JSON.stringify(@1,(@2,@3)=>typeof @3==`bigint`?@3<=0x80000000?Number(@3):@3.toString():@3)",
     "globalThis.__pkrSaveJSON(@1,(@2,@3)=>typeof @3==`bigint`?@3<=0x80000000?Number(@3):@3.toString():@3)",
     NULL, "==`bigint`?", 2, "battle-scene"},
    {"saves written with fewer calls (session)",
     "localStorage.setItem(@1(@2.sessionSlotId),@3(JSON.stringify(@4),!1)),`${@2.sessionSlotId}`",
     "localStorage.setItem(@1(@2.sessionSlotId),@3(globalThis.__pkrSaveJSON(@4),!1)),`${@2.sessionSlotId}`",
     NULL, "JSON.stringify(", 0, "battle-scene"},
    // (the first of these must come before "party names": its guard covers the code that one changes)
    {"party slots kept",
     "clearPartySlots(){this.partySlots.splice(0,this.partySlots.length),this.partySlotsContainer.removeAll(!0)}",
     "clearPartySlots(){globalThis.__pkrPartyKeep(this),this.partySlots.splice(0,this.partySlots.length),this.partySlotsContainer.removeAll(!0)}",
     NULL, "clearPartySlots(){", 0, "loading-scene", "PartyCancelButton=class", 0x05efffa4},
    {"party slots kept (opening)",
     "@1=new @2(@3,@4[@5],this.iconAnimHandler,this.partyUiMode,this.tmMoveId,this.modifierItemId);@6.add.existing(@1)",
     "@1=globalThis.__pkrPartySlot(this,@6,@3,@4[@5],()=>new @2(@3,@4[@5],this.iconAnimHandler,this.partyUiMode,this.tmMoveId,"
     "this.modifierItemId));@6.add.existing(@1)",
     NULL, "populatePartySlots(){", 0, "loading-scene"},
    {"party slots kept (icons)",
     "addPokemonIcon(@1,@2,@3,@4=.5,@5=.5,@6=!0,@7=!1){",
     "__pkrIconCode(){}addPokemonIcon(@1,@2,@3,@4=.5,@5=.5,@6=!0,@7=!1){",
     NULL, "addPokemonIcon(", 0, "battle-scene", "setSeed(", 0x7f55e2f4},
    {"party names measured with their own text",
     "@1=addTextObject(0,0,@2,@3.PARTY);for(@4=@1.displayWidth;@4>@5;)@2=`${@2.slice(0,@2.endsWith(`.`)?-2:-1).trimEnd()}.`,"
     "@1.setText(@2),@4=@1.displayWidth;@1.destroy(),this.slotName=addTextObject(0,0,@2,@3.PARTY),",
     "@1=addTextObject(0,0,@2,@3.PARTY);for(@4=@1.displayWidth;@4>@5;)@2=`${@2.slice(0,@2.endsWith(`.`)?-2:-1).trimEnd()}.`,"
     "@1.setText(@2),@4=@1.displayWidth;this.slotName=@1,",
     NULL, "this.slotName=addTextObject(", 0, "loading-scene"},
    {"shop's TM lists worked out once",
     "this.isCopy||@1(@2,this.getPoolType(),this.rerollCount);let @3=this.getModifierCount();this.typeOptions=this.getModifierTypeOptions(@3);",
     "globalThis.__pkrShop(()=>{this.isCopy||@1(@2,this.getPoolType(),this.rerollCount)},!1);let @3=this.getModifierCount();"
     "globalThis.__pkrShop(()=>{this.typeOptions=this.getModifierTypeOptions(@3)},!0);",
     NULL, "this.getModifierTypeOptions(", 0, "battle-scene"},
    {"shop's TM lists worked out once (list)",
     "getCompatibleTms(@1=!1,@2=!1,@3=!1){let @4=new Set(",
     "getCompatibleTms(@1=!1,@2=!1,@3=!1){return globalThis.__pkrTms(this,@1,@2,@3,()=>this.__pkrCompatibleTms(@1,@2,@3))}"
     "__pkrCompatibleTms(@1,@2,@3){let @4=new Set(",
     NULL, "getCompatibleTms(", 0, "loading-scene"},
    // The game parses each move's animation (battle-anims/<move>.json: AnimConfig frames) once and
    // keeps it for the session: ~0.5 MB of JS a wave late in a run (log256). js/sprite_gc.js drops
    // those of moves no Pokemon in either party has at a new biome; the game loads them again
    // through initMoveAnim before it plays them (a summoned Pokemon's moveset, LoadMoveAnimPhase
    // for called moves, a learned move), and a missing one isn't drawn rather than failing.
    {"move animations reachable for unloading",
     "function initMoveAnim(@1){return new Promise(@2=>{if(@3.has(@1)){",
     "function initMoveAnim(@1){globalThis.__pkrMoveAnims=@3;return new Promise(@2=>{if(@3.has(@1)){",
     NULL, "initMoveAnim", 0, "loading-scene"},
    // The starter select screen loads the cursor's species and plays its sprite when the load is
    // done (updateSprite), without cancelling an earlier request. loadAssets first awaits the
    // species' variant colours, so moving on quickly can finish an earlier species after a later
    // one, and its sprite then replaces the right one (log258's screenshots: Magnemite's details
    // with Giratina's sprite; much likelier on the Vita's slower loads). Only the latest request
    // plays now; without a race the same one plays as before. (The game of 2026-12 dropped
    // loadAssets' last argument: log306, the race back.) The egg hatch summary's displayPokemon
    // does the same (and plays the species' cry with it).
    {"starter sprite from the latest request only",
     "updateSprite(@1,@2,@3,@4,@5){@1.loadAssets(@2,@3,@4,@5).then(()=>{this.pokemonSprite.play(",
     "updateSprite(@1,@2,@3,@4,@5){let pkrT=this.__pkrSpriteTicket=(this.__pkrSpriteTicket|0)+1;"
     "@1.loadAssets(@2,@3,@4,@5).then(()=>{if(this.__pkrSpriteTicket!==pkrT)return;this.pokemonSprite.play(",
     NULL, "updateSprite", 0, "battle-scene"},
    {"hatch summary sprite from the latest request only",
     "displayPokemon(@1){let @2=@1.species,@3=@1.gender===1,@4=@1.formIndex,@5=@1.shiny,@6=@1.variant;"
     "this.currentPokemonSprite.setVisible(!1),@2.loadAssets(@3,@4,@5,@6).then(()=>{",
     "displayPokemon(@1){let pkrT=this.__pkrSpriteTicket=(this.__pkrSpriteTicket|0)+1,"
     "@2=@1.species,@3=@1.gender===1,@4=@1.formIndex,@5=@1.shiny,@6=@1.variant;"
     "this.currentPokemonSprite.setVisible(!1),@2.loadAssets(@3,@4,@5,@6).then(()=>{if(this.__pkrSpriteTicket!==pkrT)return;",
     NULL, "currentPokemonSprite", 0, "battle-scene"},
    {"enemy move choice remembers what it asks again",
     "getNextMove(){let @1=this.getMoveQueue();",
     "getNextMove(){return globalThis.__pkrAIChoice(this,()=>this.__pkrNextMove())}__pkrNextMove(){let @1=this.getMoveQueue();",
     NULL, "getNextMove", 0, "loading-scene"},
    {"enemy move choice keeps the speed order",
     "function sortInSpeedOrder(@1){let @2=groupPokemon(@1);return shufflePokemonList(@2),sortBySpeed(@2),@2.flat()}",
     "function sortInSpeedOrder(@1){return globalThis.__pkrSpeedOrder(@1,()=>{let @2=groupPokemon(@1);"
     "return shufflePokemonList(@2),sortBySpeed(@2),@2.flat()})}",
     NULL, "sortInSpeedOrder", 0, "loading-scene"},
    {"speed order sorts with each speed once",
     "@1.sort((@2,@3)=>{let @4=getPokemon(@2[0]).getEffectiveStat(5);return getPokemon(@3[0]).getEffectiveStat(5)-@4})",
     "globalThis.__pkrSpeedSort(@1,getPokemon)",
     NULL, "sortBySpeed", 0, "loading-scene"},
    {"starter tooltips replaced, not added (ability, passive)",
     "this.pokemonAbilityText.off(`pointerover`),this.pokemonPassiveText.off(`pointerover`)",
     "this.pokemonAbilityText.off(`pointerover`).off(`pointerout`),this.pokemonPassiveText.off(`pointerover`).off(`pointerout`)",
     NULL, "pokemonAbilityText", 2, "battle-scene"},
    {"starter tooltips replaced, not added (candy, Pokedex page)",
     "this.pokemonCandyContainer.on(`pointerover`,",
     "this.pokemonCandyContainer.off(`pointerover`).off(`pointerout`).on(`pointerover`,",
     NULL, "pokemonCandyContainer", 0, "battle-scene"},
    {"starter tooltips replaced, not added (candy)",
     "this.pokemonCandyContainer.setVisible(!0).on(`pointerover`,",
     "this.pokemonCandyContainer.setVisible(!0).off(`pointerover`).off(`pointerout`).on(`pointerover`,",
     NULL, "pokemonCandyContainer", 0, "battle-scene"},
    {"starter icons kept, not remade",
     "this.icon&&(this.remove(this.icon),this.icon.destroy()),this.icon=@1.add.sprite(-2,2,this.species.getIconAtlasKey(@2,@3,@4))"
     ".setScale(.5).setOrigin(0).setFrame(this.species.getIconId(@5,@2,@3,@4)).setTint(0),this.checkIconId(@5,@2,@3,@4),"
     "this.add(this.icon),[this.label,...this.shinyIcons,this.hiddenAbilityIcon,this.favoriteIcon,this.classicWinIcon,"
     "this.candyUpgradeIcon,this.candyUpgradeOverlayIcon].forEach(",
     "this.icon=globalThis.__pkrStarterIcon(this,@1,this.species.getIconAtlasKey(@2,@3,@4),this.species.getIconId(@5,@2,@3,@4),"
     "[this.label,...this.shinyIcons,this.hiddenAbilityIcon,this.favoriteIcon,this.classicWinIcon,this.candyUpgradeIcon,"
     "this.candyUpgradeOverlayIcon])||(this.icon&&(this.remove(this.icon),this.icon.destroy()),@1.add.sprite(-2,2,"
     "this.species.getIconAtlasKey(@2,@3,@4)).setScale(.5).setOrigin(0).setFrame(this.species.getIconId(@5,@2,@3,@4)).setTint(0)),"
     "this.checkIconId(@5,@2,@3,@4),this.add(this.icon),[this.label,...this.shinyIcons,this.hiddenAbilityIcon,this.favoriteIcon,"
     "this.classicWinIcon,this.candyUpgradeIcon,this.candyUpgradeOverlayIcon].forEach(",
     NULL, "checkIconId", 0, "battle-scene"},
    {"icon loops: destroyed icons dropped, hidden ones left",
     "for(let[@1,@2]of this.icons)@1.y=@2.restY+this.getCurrentOffset(@2.mode)",
     "globalThis.__pkrIconSync(this)",
     NULL, "updateJumpIcons", 2, "loading-scene"},
    {"starter slots from one starter list",
     "for(let @1=0;@1<81;@1++){let @2=calcStarterContainerPosition(@1),@3=new StarterContainer(@4.getAllStarters()[@1])",
     "for(let @1=0,pkrA=@4.getAllStarters();@1<81;@1++){let @2=calcStarterContainerPosition(@1),@3=new StarterContainer(pkrA[@1])",
     NULL, "calcStarterContainerPosition", 0, "battle-scene"},
    {"starter filters read once per filtering",
     "filterStarters(){this.filteredStarterIds=@1.getAllStarters().filter(",
     "filterStarters(){let pkrB=this.filterBar,pkrG=pkrB.getVals,pkrH=Object.hasOwn(pkrB,`getVals`),pkrM=new Map;"
     "pkrB.getVals=function(pkrK){let pkrV=pkrM.get(pkrK);return pkrV===void 0&&pkrM.set(pkrK,pkrV=pkrG.call(this,pkrK)),pkrV};"
     "try{return this.pkrFilterStarters()}finally{pkrH?pkrB.getVals=pkrG:delete pkrB.getVals}}"
     "pkrFilterStarters(){this.filteredStarterIds=@1.getAllStarters().filter(",
     NULL, "filteredStarterIds", 0, "battle-scene"},
};
#define NFIX (int)(sizeof FIXES / sizeof FIXES[0])

static bool ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
}

typedef struct {
    const char *at[36];
    size_t len[36];
} caps;

// "@1".."@9", "@A".."@Z": the capture's slot, else -1.
static int slot(const char *p) {
    if (p[0] != '@') return -1;
    if (p[1] >= '1' && p[1] <= '9') return p[1] - '0';
    if (p[1] >= 'A' && p[1] <= 'Z') return 10 + p[1] - 'A';
    return -1;
}

// Matches pattern p at s (end e). Returns the length matched, or 0.
static size_t match_at(const char *s, const char *e, const char *p, caps *c) {
    const char *s0 = s;
    while (*p) {
        int k = slot(p);
        if (k >= 0) {
            p += 2;
            if (c->at[k]) { // the same name again
                if ((size_t)(e - s) < c->len[k] || memcmp(s, c->at[k], c->len[k]) || (s + c->len[k] < e && ident_char(s[c->len[k]])))
                    return 0;
                s += c->len[k];
                continue;
            }
            if (s >= e || !ident_char(*s) || (*s >= '0' && *s <= '9'))
                return 0;
            const char *n = s;
            while (n < e && ident_char(*n)) n++;
            c->at[k] = s, c->len[k] = (size_t)(n - s);
            s = n;
            continue;
        }
        if (s >= e || *s != *p) return 0;
        s++, p++;
    }
    return (size_t)(s - s0);
}

// A hash of the code from s to the text `to` whatever its minified names are: identifiers of one or
// two letters that aren't members (".x") count as the same. 0: `to` isn't there.
static uint32_t guard_hash(const char *s, const char *e, const char *to) {
    size_t tl = strlen(to);
    uint32_t h = 2166136261u;
    for (const char *p = s; p + tl <= e;) {
        if (*p == *to && !memcmp(p, to, tl)) return h ? h : 1;
        const char *q = p + 1;
        if (ident_char(*p)) {
            while (q < e && ident_char(*q)) q++;
            if (q - p <= 2 && !(*p >= '0' && *p <= '9') && (p == s || p[-1] != '.')) {
                h = (h ^ '@') * 16777619u;
                p = q;
                continue;
            }
        }
        for (; p < q; p++) h = (h ^ (unsigned char)*p) * 16777619u;
    }
    return 0;
}

// Appends template t with the captures filled in.
static void expand(char *out, size_t *o, const char *t, const caps *c) {
    for (; *t; t++) {
        int k = slot(t);
        if (k >= 0) {
            t++;
            memcpy(out + *o, c->at[k], c->len[k]);
            *o += c->len[k];
        } else {
            out[(*o)++] = *t;
        }
    }
}

static size_t expanded_len(const char *t, const caps *c) {
    size_t n = 0;
    for (; *t; t++) {
        int k = slot(t);
        if (k >= 0) n += c->len[k], t++;
        else n++;
    }
    return n;
}

// The fixed source (malloc'd, *out_len set), or NULL when nothing applies.
// "battle-scene" of ".../assets/battle-scene-AbC123_x.js" (the bundler's hash dropped), else "".
static void chunk_name(const char *url, char *out, size_t n) {
    out[0] = 0;
    if (!module_chunk_url(url)) return;
    const char *b = strrchr(url, '/') + 1;
    size_t l = strlen(b) - 12; // "-" + 8-character hash + ".js"
    if (l >= n) return;
    memcpy(out, b, l), out[l] = 0;
}

// A rule that no longer finds its code changes nothing (the game's own code runs), so it only shows
// in the log, one line per rule its chunk was compiled without, and in js/compat.js's message.
// Compiling happens once per game update (later starts load the compiled code), so the rules missed
// are also written beside the compiled code (.miss) and read again when that is loaded.
// The chunk is the one with at least one of its rules' markers, or a big one: a build can have more
// chunks of a name (2026-11-30: a 0 KB loading-scene-Bd_SGN5S.js beside the real one).
#define BIG_CHUNK (100 * 1024)
#define NAMES 8
static pthread_mutex_t miss_lock = PTHREAD_MUTEX_INITIALIZER; // (chunks are compiled on worker threads)
static char *missed;                                          // "file\trule\twhy\n"...
static char names_loaded[NAMES][64];                          // chunks with rules, whichever file they came in
static int nloaded;

static bool has_rules(const char *name) {
    for (int f = 0; f < NFIX; f++)
        if (!strcmp(FIXES[f].chunk, name)) return true;
    return false;
}

static void miss_path(const char *bc_path, char *out, size_t n) {
    const char *dot = strrchr(bc_path, '.');
    snprintf(out, n, "%.*s.miss", (int)(dot ? dot - bc_path : (long)strlen(bc_path)), bc_path);
}

// Adds "file\trule\twhy" lines to the list and the log; those there already are left out.
static void note_missed(char *lines) {
    char *save = NULL;
    for (char *l = strtok_r(lines, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *rule = strchr(l, '\t'), *why = rule ? strchr(rule + 1, '\t') : NULL;
        if (!why) continue;
        pthread_mutex_lock(&miss_lock);
        size_t old = missed ? strlen(missed) : 0, n = strlen(l);
        char *m = missed && strstr(missed, l) ? NULL : realloc(missed, old + n + 2);
        if (m) memcpy(m + old, l, n), memcpy(m + old + n, "\n", 2), missed = m;
        pthread_mutex_unlock(&miss_lock);
        if (m) host_log("[gamefix] WARNING %.*s: \"%.*s\" %s", (int)(rule - l), l, (int)(why - rule - 1), rule + 1, why + 1);
    }
}

static void warn_missed(const char *url, const char *bc_path, size_t len, const int *hits, const bool *has_marker) {
    char name[64], path[720];
    chunk_name(url, name, sizeof name);
    if (!name[0] || !has_rules(name)) return;
    bool ours = len > BIG_CHUNK;
    for (int f = 0; f < NFIX && !ours; f++) ours = has_marker[f] && !strcmp(FIXES[f].chunk, name);
    if (!ours) return;
    const char *base = strrchr(url, '/') + 1;
    char lines[NFIX * 200];
    size_t o = 0;
    lines[0] = 0;
    for (int f = 0; f < NFIX; f++) {
        const fix *x = &FIXES[f];
        int max = x->max > 0 ? x->max : 1;
        if (strcmp(x->chunk, name) || hits[f] >= max || (!has_marker[f] && x->old)) continue;
        bool other = false; // another form of the rule (the same name) applied, or is in the list
        for (int g = 0; g < NFIX && !other; g++)
            other = g != f && !strcmp(FIXES[g].name, x->name) && (hits[g] >= (FIXES[g].max > 0 ? FIXES[g].max : 1) || (g < f && !hits[f]));
        if (other || sizeof lines - o < 200) continue;
        if (hits[f]) o += (size_t)snprintf(lines + o, 200, "%.60s\t%.60s\tmatched %d of %d places: the game changed that code\n", base, x->name, hits[f], max);
        else o += (size_t)snprintf(lines + o, 200, "%.60s\t%.60s\tnot applied: the game changed that code (its own code runs)\n", base, x->name);
    }
    if (o) snprintf(path, sizeof path, "%s/bytecode", g_cfg.data_dir), mkdir(path, 0777);
    miss_path(bc_path, path, sizeof path);
    FILE *fp = o ? fopen(path, "wb") : NULL;
    if (fp) fwrite(lines, 1, o, fp), fclose(fp);
    if (!o) remove(path);
    note_missed(lines);
}

// A module was loaded, compiled now or before.
void gamefix_loaded(const char *url, const char *bc_path) {
    char name[64], path[720], lines[NFIX * 200];
    chunk_name(url, name, sizeof name);
    if (g_cfg.no_gamefix || !name[0] || !has_rules(name)) return;
    pthread_mutex_lock(&miss_lock);
    bool known = false;
    for (int i = 0; i < nloaded && !known; i++) known = !strcmp(names_loaded[i], name);
    if (!known && nloaded < NAMES) snprintf(names_loaded[nloaded++], sizeof names_loaded[0], "%s", name);
    pthread_mutex_unlock(&miss_lock);
    miss_path(bc_path, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    lines[fread(lines, 1, sizeof lines - 1, f)] = 0;
    fclose(f);
    note_missed(lines);
}

// The rules missed so far, and with an empty rule the chunks no loaded file is named after. To be freed.
char *gamefix_missed(void) {
    if (g_cfg.no_gamefix) return NULL;
    pthread_mutex_lock(&miss_lock);
    size_t n = missed ? strlen(missed) : 0, cap = n + NAMES * 160 + 1;
    char *out = malloc(cap);
    if (out) {
        memcpy(out, missed ? missed : "", n + 1);
        for (int f = 0; f < NFIX; f++) {
            const char *c = FIXES[f].chunk;
            bool seen = false;
            for (int i = 0; i < nloaded && !seen; i++) seen = !strcmp(names_loaded[i], c);
            for (int g = 0; g < f && !seen; g++) seen = !strcmp(FIXES[g].chunk, c); // listed already
            if (!seen && cap - n > 160) n += (size_t)snprintf(out + n, 160, "%.60s\t\tno file of that name was loaded: none of its rules ran\n", c);
        }
    }
    pthread_mutex_unlock(&miss_lock);
    return out;
}

char *gamefix_source(const char *url, const char *bc_path, const char *src, size_t len, size_t *out_len) {
    if (g_cfg.no_gamefix || !src) return NULL;
    int hits_of[NFIX];
    memset(hits_of, 0, sizeof hits_of);
    // Cheap test first: every chunk passes through here.
    bool has_marker[NFIX], any = false;
    for (int f = 0; f < NFIX; f++) {
        const char *mk = FIXES[f].marker;
        size_t ml = strlen(mk);
        has_marker[f] = false;
        for (size_t i = 0; !has_marker[f] && i + ml <= len; i++) has_marker[f] = src[i] == mk[0] && !memcmp(src + i, mk, ml);
        any |= has_marker[f];
    }
    if (!any) {
        warn_missed(url, bc_path, len, hits_of, has_marker);
        return NULL;
    }

    char *cur = NULL;
    size_t cur_len = len;
    const char *in = src;
    char applied[2048] = ""; // every rule's name: the battle scene chunk has over a dozen
    for (int f = 0; f < NFIX; f++) {
        const fix *x = &FIXES[f];
        if (!has_marker[f]) continue;
        const char *e = in + cur_len;
        int hits = 0, max = x->max > 0 ? x->max : 1;
        for (const char *s = in; s < e && hits < max; s++) {
            if (x->find[0] == '@' ? s > in && ident_char(s[-1]) : *s != x->find[0]) continue;
            caps c = {0};
            size_t m = match_at(s, e, x->find, &c);
            if (!m) continue;
            if (x->before) {
                size_t blen = expanded_len(x->before, &c);
                char *b = malloc(blen + 1);
                size_t bo = 0;
                expand(b, &bo, x->before, &c);
                b[bo] = 0;
                const char *from = s - in > 800 ? s - 800 : in;
                bool found = false;
                for (const char *q = from; !found && q + blen <= s; q++) found = !memcmp(q, b, blen);
                free(b);
                if (!found) continue;
            }
            if (x->guard_to) {
                uint32_t h = guard_hash(s, e, x->guard_to);
                if (h != x->guard) {
                    host_log("[gamefix] \"%s\": the code it relies on is 0x%08x here, not 0x%08x", x->name, h, x->guard);
                    continue;
                }
            }
            size_t rlen = expanded_len(x->replace, &c);
            char *out = malloc(cur_len - m + rlen + 1);
            if (!out) break;
            size_t o = (size_t)(s - in);
            memcpy(out, in, o);
            expand(out, &o, x->replace, &c);
            memcpy(out + o, s + m, (size_t)(e - (s + m)));
            o += (size_t)(e - (s + m));
            out[o] = 0;
            size_t next = (size_t)(s - in) + rlen; // go on after the rewritten text
            free(cur);
            cur = out, in = out, cur_len = o, e = in + cur_len;
            s = in + next - 1;
            hits++;
        }
        hits_of[f] = hits;
        if (hits) snprintf(applied + strlen(applied), sizeof applied - strlen(applied), "%s%s", applied[0] ? ", " : "", x->name);
    }
    warn_missed(url, bc_path, len, hits_of, has_marker);
    if (!cur) return NULL;
    const char *base = strrchr(url, '/');
    host_log("[gamefix] %s: %s", base ? base + 1 : url, applied);
    *out_len = cur_len;
    return cur;
}
