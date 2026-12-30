/** Leaves the engine when a program ends itself, as `os.exit` and `sys.exit` do. */
export class ProgramEnd extends Error {
  readonly status: number;

  constructor(status: number) {
    super(`the program ended itself with status ${status}`);
    this.status = status;
  }
}

/** An engine that is cut to its program names the functions that it lacks, so a trace
 *  tells that one was called all the same. */
export function explained(error: unknown): Error {
  const { name, status } = Object(error);
  if (name === "ExitStatus") {
    return new ProgramEnd(status);
  }
  const lacking =
    error instanceof WebAssembly.RuntimeError &&
    /\bwithout (\w+)/.exec(error.stack ?? "");
  if (lacking) {
    return Error(`this engine was made without function ${lacking[1]}`, {
      cause: error
    });
  }
  return error instanceof Error ? error : Error(String(error));
}

/** The error that a program tells in TEXT, such as "ValueError: odd". */
export function toldError(text: string): Error {
  const [, kind, message] = /^([A-Za-z_][\w.]*): ([^]*)$/.exec(text) ?? [];
  const error = Error(message ?? text);
  if (kind) {
    error.name = kind;
  }
  return error;
}
