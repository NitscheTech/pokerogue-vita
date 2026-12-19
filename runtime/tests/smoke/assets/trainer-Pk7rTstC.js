// SPDX-License-Identifier: AGPL-3.0-only
// BattleScene.addEnemyPokemon (src/battle-scene.ts) and Pokemon.init / updateInfo (src/field/pokemon.ts,
// Pagefault Games) as their bundler emits them, for the smoke test of src/gamefix.c. The scene, battle
// info class and log are parameters.
export function make(b,Info,log){class Pokemon{constructor(e,t){this.name=e,this.trainerSlot=t,this.hp=10,this.battleInfo=void 0}init(){this.fieldPosition=1,this.initBattleInfo(),b.fieldUI.addAt(this.battleInfo,0);let getSprite=()=>0;getSprite()}initBattleInfo(){this.battleInfo=new Info(this.name),log.push(`built ${this.name}`)}showInfo(){this.battleInfo.show()}updateInfo(e){return this.battleInfo.updateInfo(this,e)}toggleStats(e){this.battleInfo.stats=e}destroy(){this.battleInfo?.destroy()}}class BattleScene{addEnemyPokemon(e,t){let n=new Pokemon(e,t);return n.init(),n}removePokemonFromPlayerParty(e){log.push(`removed ${e.name}`)}}return{BattleScene,Pokemon}}
