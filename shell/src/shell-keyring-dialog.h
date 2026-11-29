#pragma once

#define GCR_API_SUBJECT_TO_CHANGE
#include <gcr/gcr.h>

#include "shell-keyring-prompt.h"
#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_KEYRING_DIALOG (shell_keyring_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellKeyringDialog, shell_keyring_dialog, SHELL, KEYRING_DIALOG, ShellModalDialog)

ShellKeyringDialog *shell_keyring_dialog_new        (void);
ShellKeyringPrompt *shell_keyring_dialog_get_prompt (ShellKeyringDialog *self);

#define SHELL_TYPE_KEYRING_PROMPTER (shell_keyring_prompter_get_type ())
G_DECLARE_FINAL_TYPE (ShellKeyringPrompter, shell_keyring_prompter, SHELL, KEYRING_PROMPTER, GcrSystemPrompter)

ShellKeyringPrompter *shell_keyring_prompter_new     (void);
void                  shell_keyring_prompter_enable  (ShellKeyringPrompter *self);
void                  shell_keyring_prompter_disable (ShellKeyringPrompter *self);

G_END_DECLS
