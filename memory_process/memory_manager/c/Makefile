CC = gcc
CFLAGS = -Wall -Wextra -O2 -g -pthread -D_GNU_SOURCE
LDFLAGS = -pthread -ldl -rdynamic

# 目标
TARGET = mem_demo
LIBRARY = libmemory_manager.a

# 源文件
SRCS = memory_manager.c example.c
OBJS = $(SRCS:.c=.o)
LIB_OBJS = memory_manager.o

# 调试版本
DEBUG_CFLAGS = -DMEMORY_DEBUG

# 默认目标
all: release

# 发布版本
release: $(TARGET)

# 调试版本
debug: CFLAGS += $(DEBUG_CFLAGS)
debug: $(TARGET)

# 主程序
$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# 静态库
$(LIBRARY): $(LIB_OBJS)
	ar rcs $@ $^

# 编译规则
%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# 清理
clean:
	rm -f $(TARGET) $(LIBRARY) $(OBJS)
	rm -f memory_state.txt

# 安装库和头文件
install: $(LIBRARY)
	cp $(LIBRARY) /usr/local/lib/
	cp memory_manager.h /usr/local/include/

# 卸载
uninstall:
	rm -f /usr/local/lib/$(LIBRARY)
	rm -f /usr/local/include/memory_manager.h

# 运行测试
test: $(TARGET)
	./$(TARGET)

# 内存检查
memcheck: debug
	valgrind --leak-check=full --show-leak-kinds=all ./$(TARGET)

# 代码分析
analyze: clean
	scan-build make

# 压力测试
stress: $(TARGET)
	for i in $$(seq 1 10); do \
		echo "Run $$i:"; \
		./$(TARGET) 2>&1 | tail -5; \
		echo; \
	done

.PHONY: all release debug clean install uninstall test memcheck analyze stress

