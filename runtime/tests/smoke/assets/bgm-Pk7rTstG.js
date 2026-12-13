// SPDX-License-Identifier: AGPL-3.0-only
// SceneBase.loadBgm (src/scene-base.ts, Pagefault Games) as its bundler emits it, for the smoke test of
// src/gamefix.c. Phaser's namespace (M) and the scene's other members are parameters.
export function make(M,base){class Scene extends base{async loadBgm(e){let{promise:t,resolve:n,reject:r}=Promise.withResolvers(),i=`filecomplete-audio-${e}`,onComplete=()=>{this.load.off(M.Loader.Events.FILE_LOAD_ERROR,onError),n()},onError=t=>{t.key===e&&(this.load.off(i,onComplete),this.load.off(M.Loader.Events.FILE_LOAD_ERROR,onError),r(Error(`Failed to load BGM: ${e}`)))};return this.load.once(i,onComplete),this.load.on(M.Loader.Events.FILE_LOAD_ERROR,onError),this.load.start(),await t}}return Scene}
