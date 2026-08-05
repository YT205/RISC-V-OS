#include "syscall.h"
#include "string.h"
#include "shell.h"

#define BUFSIZE 1024
#define MAXARGS 8
#define MAX_CMDS 2

struct command {
	char* argv[MAXARGS + 1];
	int argc;
	char* input_file;  // NULL if no input redirection
	char* output_file; // NULL if no output redirection
};

char* find_terminator(char* buf) {
	char* p = buf;
	while(*p) {
		switch(*p) {
			case ' ':
			case '\0':
			case FIN:
			case FOUT:
			case PIPE:
				return p;
			default:
				p++;
				break;
		}
	}
	return p;
}

char* parse_command(char* buf, struct command* cmd) {
	int argc = 0;
	char temp;
	char *head, *end;
	head = buf;
	cmd->input_file = NULL;
	cmd->output_file = NULL;

	// Skip leading spaces
	while(*head == ' ') head++;

	if (*head == '\0' || *head == PIPE) {
		cmd->argc = 0;
		cmd->argv[0] = NULL;
		return head;
	}

	for(;;) { // find each argv
		while(*head == ' ') head++;
		if (*head == '\0' || *head == PIPE) {
			cmd->argc = argc;
			cmd->argv[argc] = NULL;
			return head;
		}
		
		cmd->argv[argc++] = head;
		end = find_terminator(head);

		// Process the terminator
		temp = *end;
		*end = '\0';
		
		switch(temp) {
			case ' ':
				// Move to next argument
				head = end + 1;
				while(*head == ' ') head++;
				break;

			case '\0':
			case PIPE:
				// End of command
				cmd->argc = argc;
				cmd->argv[argc] = NULL;
				return end;

			case FOUT:
				// Output redirection
				head = end + 1;
				while(*head == ' ') head++;
				if (*head == '\0' || *head == PIPE) {
					// Missing filename
					cmd->argc = argc;
					cmd->argv[argc] = NULL;
					return head;
				}
				end = find_terminator(head);
				temp = *end;
				*end = '\0';
				cmd->output_file = head;
				if (temp == '\0' || temp == PIPE) {
					cmd->argc = argc;
					cmd->argv[argc] = NULL;
					return end;
				}
				head = end + 1;
				while(*head == ' ') head++;
				break;
				
			case FIN:
				// Input redirection
				head = end + 1;
				while(*head == ' ') head++;
				if (*head == '\0' || *head == PIPE) {
					// Missing filename
					cmd->argc = argc;
					cmd->argv[argc] = NULL;
					return head;
				}
				end = find_terminator(head);
				temp = *end;
				*end = '\0';
				cmd->input_file = head;
				if (temp == '\0' || temp == PIPE) {
					cmd->argc = argc;
					cmd->argv[argc] = NULL;
					return end;
				}
				head = end + 1;
				while(*head == ' ') head++;
				break;

			default:
				head = end + 1;
				break;
		}
	}
}

void resolve_path(char* cmd, char* resolved, int bufsz) {
	if (strchr(cmd, '/') != NULL) {
		strncpy(resolved, cmd, bufsz - 1);
		resolved[bufsz - 1] = '\0';
	} else {
		snprintf(resolved, bufsz, "c/%s", cmd);
	}
}

// Prefix relative program paths with "c/".
static int prepare_program(const char *raw, char *resolved, int bufsz) {
	if (raw == NULL || raw[0] == '\0')
		return -1;
	resolve_path((char *)raw, resolved, bufsz);
	return 0;
}

int setup_redirection(struct command* cmd, int stdin_fd, int stdout_fd, int* input_fd, int* output_fd) {
	*input_fd = stdin_fd;
	*output_fd = stdout_fd;

	if (cmd->input_file != NULL) {
		*input_fd = _open(STDIN, cmd->input_file);
		if (*input_fd < 0) {
			_write(CONSOLEOUT, "shell: cannot open input file: ", 31);
			_write(CONSOLEOUT, cmd->input_file, strlen(cmd->input_file));
			_write(CONSOLEOUT, "\n", 1);
			return -1;
		}
	}

	if (cmd->output_file != NULL) {
		int test_fd = _open(-1, cmd->output_file);
		if (test_fd >= 0) {
			_close(test_fd);
			_fsdelete(cmd->output_file);
		}
		if (_fscreate(cmd->output_file) < 0) {
			_write(CONSOLEOUT, "shell: cannot create output file: ", 34);
			_write(CONSOLEOUT, cmd->output_file, strlen(cmd->output_file));
			_write(CONSOLEOUT, "\n", 1);
			if (*input_fd != stdin_fd) _close(*input_fd);
			return -1;
		}
		*output_fd = _open(STDOUT, cmd->output_file);
		if (*output_fd < 0) {
			_write(CONSOLEOUT, "shell: cannot open output file: ", 32);
			_write(CONSOLEOUT, cmd->output_file, strlen(cmd->output_file));
			_write(CONSOLEOUT, "\n", 1);
			if (*input_fd != stdin_fd) _close(*input_fd);
			return -1;
		}
	}

	return 0;
}

static void exec_command_in_process(struct command* cmd, int stdin_fd, int stdout_fd) {
	if (cmd->argc == 0) {
		_exit();
	}

	char resolved_path[BUFSIZE];
	if (prepare_program(cmd->argv[0], resolved_path, BUFSIZE) < 0) {
		_exit();
	}

	int prog_fd = _open(-1, resolved_path);
	if (prog_fd < 0) {
		_write(CONSOLEOUT, "shell: cannot open ", 19);
		_write(CONSOLEOUT, resolved_path, strlen(resolved_path));
		_write(CONSOLEOUT, "\n", 1);
		_exit();
	}

	int input_fd, output_fd;
	if (setup_redirection(cmd, stdin_fd, stdout_fd, &input_fd, &output_fd) < 0) {
		_close(prog_fd);
		_exit();
	}

	// Set up stdin/stdout
	if (input_fd != STDIN) {
		_close(STDIN);
		_uiodup(input_fd, STDIN);
		_close(input_fd);
	}
	if (output_fd != STDOUT) {
		_close(STDOUT);
		_uiodup(output_fd, STDOUT);
		_close(output_fd);
	}

	_exec(prog_fd, cmd->argc, cmd->argv);
	
	_write(CONSOLEOUT, "shell: exec failed\n", 19);
	_close(prog_fd);
	_exit();
}

static int execute_command(struct command* cmd, int stdin_fd, int stdout_fd) {
	if (cmd->argc == 0 || cmd->argv[0] == NULL) {
		return 0; // Empty command
	}

	char resolved_path[BUFSIZE];
	if (prepare_program(cmd->argv[0], resolved_path, BUFSIZE) < 0) {
		return -1;
	}

	int prog_fd = _open(-1, resolved_path);
	if (prog_fd < 0) {
		_write(CONSOLEOUT, "shell: cannot open ", 19);
		_write(CONSOLEOUT, resolved_path, strlen(resolved_path));
		_write(CONSOLEOUT, "\n", 1);
		return -1;
	}

	int input_fd, output_fd;
	if (setup_redirection(cmd, stdin_fd, stdout_fd, &input_fd, &output_fd) < 0) {
		_close(prog_fd);
		return -1;
	}

	int pid = _fork();
	if (pid == 0) {
		if (input_fd != STDIN) {
			_close(STDIN);
			_uiodup(input_fd, STDIN);
		}
		if (output_fd != STDOUT) {
			_close(STDOUT);
			_uiodup(output_fd, STDOUT);
		}
		
		_exec(prog_fd, cmd->argc, cmd->argv);
		
		_write(CONSOLEOUT, "shell: exec failed\n", 19);
		_close(prog_fd);
		if (input_fd != stdin_fd) _close(input_fd);
		if (output_fd != stdout_fd) _close(output_fd);
		_exit();
	} else if (pid > 0) {
		_wait(pid);
		
		_close(prog_fd);
		if (input_fd != stdin_fd) _close(input_fd);
		if (output_fd != stdout_fd) _close(output_fd);
		
		return 0;
	} else {
		_write(CONSOLEOUT, "shell: fork failed\n", 19);
		_close(prog_fd);
		if (input_fd != stdin_fd) _close(input_fd);
		if (output_fd != stdout_fd) _close(output_fd);
		return -1;
	}
}

int execute_pipe(struct command* cmd1, struct command* cmd2) {
	int rfd, wfd;
	
	if (_pipe(&wfd, &rfd) < 0) {
		_write(CONSOLEOUT, "shell: pipe creation failed\n", 28);
		return -1;
	}
	
	int pid1 = _fork();
	if (pid1 == 0) {
		_close(STDOUT);
		_uiodup(wfd, STDOUT);
		_close(rfd);
		_close(wfd);
		
		exec_command_in_process(cmd1, STDIN, STDOUT);
		_exit();
	} else if (pid1 < 0) {
		_write(CONSOLEOUT, "shell: fork failed\n", 19);
		_close(rfd);
		_close(wfd);
		return -1;
	}
	
	int pid2 = _fork();
	if (pid2 == 0) {
		_close(STDIN);
		_uiodup(rfd, STDIN);
		_close(rfd);
		_close(wfd);
		
		exec_command_in_process(cmd2, STDIN, STDOUT);
		_exit();
	} else if (pid2 < 0) {
		_write(CONSOLEOUT, "shell: fork failed\n", 19);
		_close(rfd);
		_close(wfd);
		_wait(pid1);
		return -1;
	}
	
	_close(rfd);
	_close(wfd);
	_wait(pid1);
	_wait(pid2);
	
	return 0;
}

int main()
{
    char buf[BUFSIZE];
	struct command cmd1, cmd2;

  	_open(CONSOLEOUT, "dev/uart1");	
	_close(STDIN);              	
	_uiodup(CONSOLEOUT, STDIN); 
	_close(STDOUT);     
	_uiodup(CONSOLEOUT, STDOUT); 

	printf("Starting 391 Shell\n");

	for (;;)
	{
		printf("LUMON OS> ");
		char* input = getsn(buf, BUFSIZE - 1);
		
		if (input == NULL)
			continue;
			
		int len = strlen(input);
		while (len > 0 && (input[len-1] == ' ' || input[len-1] == '\n' || input[len-1] == '\r' || input[len-1] == '\t')) {
			input[len-1] = '\0';
			len--;
		}
		
		if (input[0] == '\0')
			continue;

		if (0 == strcmp(buf, "exit"))
			_exit();

		char* rest = parse_command(buf, &cmd1);
		
		if (cmd1.argc == 0 || cmd1.argv[0] == NULL)
			continue;
		
		if (*rest == PIPE) {
			rest = parse_command(rest + 1, &cmd2);
			if (cmd2.argc == 0 || cmd2.argv[0] == NULL) {
				_write(CONSOLEOUT, "shell: syntax error: pipe with no command\n", 44);
				continue;
			}
			execute_pipe(&cmd1, &cmd2);
		} else {
			execute_command(&cmd1, STDIN, STDOUT);
		}
	}
}



