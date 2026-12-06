from emitters import cpp, markdown, typescript
from emitters.base import EmitError, Emitter

EMITTERS = {
    cpp.CppEmitter.name: cpp.CppEmitter,
    markdown.MarkdownEmitter.name: markdown.MarkdownEmitter,
    typescript.TypeScriptEmitter.name: typescript.TypeScriptEmitter,
}

__all__ = ["EMITTERS", "EmitError", "Emitter"]
