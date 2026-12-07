// Hand-rolled client bundle: wraps source, CSS and translations in the lazy
// CommonJS factory that DSH's client module loader expects. No dependencies;
// run `node client/build.mjs` after editing any of those inputs.
import { readFile, writeFile } from 'node:fs/promises'
import { fileURLToPath } from 'node:url'
import { Script } from 'node:vm'

const id = '@local/agent-buddy-dsh-relay'
const dir = new URL('./', import.meta.url)
// Normalize CRLF so the bundle is byte-identical no matter how the sources were checked out.
const read = async (name) => (await readFile(new URL(name, dir), 'utf8')).replace(/\r\n/g, '\n')
const source = await read('client-source.js')
const css = await read('ui.css')
const airSource = (await read('air-city-state.js')).replace(/^export /gm, '')
const airLocales = Object.fromEntries(await Promise.all(['en', 'zh'].map(async language =>
  [language, JSON.parse(await read(`../locale/${language}.json`)).airCity])))
const artifact =
  "window.__ModuleLoader__.load({\n id: '" + id + "',\n factory(require) {\n" +
  ' const CSS_TEXT = ' + JSON.stringify(css) + ';\n' +
  ' const AIR_LOCALES = ' + JSON.stringify(airLocales) + ';\n' +
  airSource + '\n' + source + '\n }\n});\n'
new Script(artifact, { filename: 'client.js' }) // syntax check
await writeFile(new URL('client.js', dir), artifact, 'utf8')
console.log('Built ' + fileURLToPath(new URL('client.js', dir)) + ' (' + Buffer.byteLength(artifact) + ' bytes)')
