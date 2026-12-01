# msu-3sem-proj-1-shell (`mysh`)

Учебный POSIX-совместимый командный интерпретатор для UNIX/Linux на языке C (стандарт **C23**).

## Сборка

```bash
make all
make debug
make test
make integration
make clean
```

## Режимы запуска

```bash
./mysh                             # интерактивный режим
./mysh -c 'команда'                # выполнение одной строки
./mysh < script.sh                 # чтение команд из стандартного потока ввода
./mysh --dump-tokens -c 'команда'  # отладочный вывод потока лексем
./mysh --dump-ast -c 'команда'     # отладочный вывод синтаксического дерева
```
