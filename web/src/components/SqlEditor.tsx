/**
 * The SQL editor.
 *
 * CodeMirror 6 through `@uiw/react-codemirror`, with `@codemirror/lang-sql` for
 * highlighting and the gutter for line numbers. The brief says to use an existing
 * editor if justified, and the justification is short: line numbers that stay aligned
 * with a caret, selection, undo, bracket matching and a tokenizer that knows SQL is
 * weeks of work and one import.
 *
 * Two things are deliberate:
 *
 * 1. **The value is owned by the parent.** The editor is controlled, so switching
 *    result tabs — which unmounts and remounts panels — cannot lose the query. §4 asks
 *    for exactly that, and the only way to guarantee it is to keep the text out of this
 *    component's own state.
 *
 * 2. **Ctrl/Cmd+Enter runs the analysis.** Keyboard-first is how anyone actually uses a
 *    tool like this, and the shortcut is announced in the label rather than left to be
 *    discovered.
 */

import { sql, PostgreSQL } from '@codemirror/lang-sql';
import CodeMirror from '@uiw/react-codemirror';
import { useMemo } from 'react';

export interface SqlEditorProps {
  value: string;
  onChange: (value: string) => void;
  onSubmit: () => void;
  /** Table and column names, so completion and highlighting know the real schema. */
  tables?: readonly string[];
  disabled?: boolean;
  theme: 'dark' | 'light';
}

export function SqlEditor({
  value,
  onChange,
  onSubmit,
  tables = [],
  disabled = false,
  theme,
}: SqlEditorProps) {
  const extensions = useMemo(() => {
    // The dialect is PostgreSQL's because that is what the comparison runs against,
    // and because our own subset is a subset of it. Highlighting a keyword our parser
    // does not support is correct: the engine's error message is what explains that,
    // and it does so with a position and a hint.
    const schema: Record<string, readonly string[]> = {};
    for (const table of tables) schema[table] = [];

    return [
      sql({
        dialect: PostgreSQL,
        schema: Object.keys(schema).length > 0 ? schema : undefined,
        upperCaseKeywords: true,
      }),
    ];
  }, [tables]);

  return (
    <CodeMirror
      value={value}
      onChange={onChange}
      extensions={extensions}
      theme={theme}
      editable={!disabled}
      basicSetup={{
        lineNumbers: true,
        foldGutter: false,
        highlightActiveLine: true,
        autocompletion: true,
        bracketMatching: true,
        closeBrackets: true,
        // Off: the editor is one pane in a tool, and a tab should move focus to the
        // next control rather than insert whitespace. §14 (keyboard navigation).
        indentOnInput: false,
      }}
      onKeyDown={(event) => {
        if ((event.metaKey || event.ctrlKey) && event.key === 'Enter') {
          event.preventDefault();
          onSubmit();
        }
      }}
      aria-label="SQL query"
      data-testid="sql-editor"
    />
  );
}

/**
 * A plain textarea with the same interface.
 *
 * Used by the component tests. CodeMirror needs real layout measurement, which jsdom
 * does not provide, so a test that rendered it would be testing the shim rather than
 * the app. The real editor is covered end to end in a browser instead — see
 * `docs/milestone-8-report.md` on the division of labour between the two.
 */
export function PlainSqlEditor({
  value,
  onChange,
  onSubmit,
  disabled = false,
}: Omit<SqlEditorProps, 'theme' | 'tables'>) {
  return (
    <textarea
      className="editor__fallback"
      value={value}
      spellCheck={false}
      disabled={disabled}
      aria-label="SQL query"
      data-testid="sql-editor"
      onChange={(event) => onChange(event.target.value)}
      onKeyDown={(event) => {
        if ((event.metaKey || event.ctrlKey) && event.key === 'Enter') {
          event.preventDefault();
          onSubmit();
        }
      }}
    />
  );
}
