// Starts bober lsp in the workspace's root, where its paths are relative to: the bober the bober.path setting names,
// relative to the root, else the workspace's build/bin/bober if there is one, as in the bober repo (rebuild it with
// build/bin/bober run -release src/bober.bob help after editing the compiler), else the bober on the PATH. Reload the window
// after changing either. Debugs a program by that bober too: bober dbg -launch builds it and says how lldb-dap launches
// it, which bober dbg -dap serves.
const { execFile } = require("child_process")
const { existsSync } = require("fs")
const { delimiter, join, resolve } = require("path")
const { DebugAdapterExecutable, debug, window, workspace } = require("vscode")
const { LanguageClient } = require("vscode-languageclient/node")

let client

exports.activate = () => {
	const folder = workspace.workspaceFolders?.[0]
	if (!folder) {
		return
	}
	const root = folder.uri.fsPath
	const set = workspace.getConfiguration("bober", folder).get("path")
	const path = (process.env.PATH ?? "").split(delimiter).filter(d => d != "").map(d => join(d, "bober"))
	const bober = (set ? [resolve(root, set)] : [join(root, "build/bin/bober"), ...path]).find(f => existsSync(f))
	const tried = set ? `${resolve(root, set)}, which bober.path names` : `${join(root, "build/bin/bober")} or bober on the PATH`
	if (!bober) {
		window.showErrorMessage(`bober: no language server, as there is no ${tried}`)
		return
	}
	debug.registerDebugAdapterDescriptorFactory("bober", {
		createDebugAdapterDescriptor: () => new DebugAdapterExecutable(bober, ["dbg", "-dap"], { cwd: root }),
	})
	debug.registerDebugConfigurationProvider("bober", {
		resolveDebugConfigurationWithSubstitutedVariables: (_, config) => new Promise(done => {
			const program = config.program ?? window.activeTextEditor?.document.fileName
			if (!program) {
				window.showErrorMessage("bober dbg: no program, as no file is open")
				return done(undefined)
			}
			const args = ["dbg", "-launch", program, "--", ...(config.args ?? [])]
			execFile(bober, args, { cwd: config.cwd ?? root }, (e, out, err) => {
				if (e) {
					window.showErrorMessage(`bober dbg: ${(out + err).trim() || e.message}`)
					done(undefined)
				} else {
					done({ name: "bober", ...config, type: "bober", request: "launch", ...JSON.parse(out) })
				}
			})
		}),
	})
	const server = { command: bober, args: ["lsp"], options: { cwd: root } }
	client = new LanguageClient("bober", "bober", server, { documentSelector: [{ language: "bober" }] })
	client.start()
}

exports.deactivate = () => client?.stop()
