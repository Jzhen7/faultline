// Prints trace hashes from the WebAssembly build, in the format of `faultline-sim hashes`.
import { pathToFileURL } from "node:url";
const { default: load } = await import(pathToFileURL(process.argv[2]).href);
const wasm = await load();
process.stdout.write(wasm.ccall("fl_hashes", "string", ["number"], [40]));
