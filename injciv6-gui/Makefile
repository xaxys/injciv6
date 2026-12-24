# Copyright (C) 2023 xaxys. All rights reserved.
# injciv6-gui v2：纯 Go 构建（无 cgo），不修改全局 go env。
PACKAGE_NAME := injciv6-gui

GO         ?= go
TARGET     := $(PACKAGE_NAME).exe
BIN_DIR    := ../bin
VERSION    := 0.4.1
BUILD_TAGS := $(shell git describe --tags --always --dirty=-dev)
ifeq ($(OS),Windows_NT)
BUILD_TIME := $(shell powershell -NoProfile -Command "Get-Date -Format 'yyyy-MM-dd HH:mm:ss'")
else
BUILD_TIME := $(shell date '+%Y-%m-%d %H:%M:%S')
endif
GIT_COMMIT := $(shell git rev-parse --short HEAD)
GO_VERSION := $(subst go version ,,$(shell $(GO) version))
GOWINRES   ?= go-winres

LDFLAGS := -s -w -H windowsgui \
	-X 'injciv6-gui/ui.Version=$(VERSION)' \
	-X 'injciv6-gui/ui.BuildTags=$(BUILD_TAGS)' \
	-X 'injciv6-gui/ui.BuildTime=$(BUILD_TIME)' \
	-X 'injciv6-gui/ui.GitCommit=$(GIT_COMMIT)' \
	-X 'injciv6-gui/ui.GoVersion=$(GO_VERSION)'

# 仅对本次 make 生效的环境变量（不会写入全局 go env）
export CGO_ENABLED := 0
export GOOS := windows
export GOARCH := amd64

all: gen build

setup:
	@$(GO) install github.com/tc-hib/go-winres@latest

gen:
	@echo Generating resources...
	@$(GOWINRES) make --arch amd64

build:
	@echo Building $(PACKAGE_NAME) $(VERSION) ...
	@$(GO) build -trimpath -ldflags="$(LDFLAGS)" -o $(BIN_DIR)/$(TARGET) .
	-@if exist "$(BIN_DIR)\$(TARGET)~" del /q "$(BIN_DIR)\$(TARGET)~" 2>nul

test:
	@$(GO) vet ./...
	@$(GO) test ./core/... -count=1

run: build
	@$(BIN_DIR)/$(TARGET)

clean:
ifeq ($(OS),Windows_NT)
	-@del /q rsrc_windows_*.syso 2>nul
else
	@rm -f rsrc_windows_*.syso
endif

.PHONY: all gen setup build test run clean
