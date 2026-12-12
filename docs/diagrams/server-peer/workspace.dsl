workspace "NewWod 서버 간 연결" "다중 인스턴스 연결과 책임의 설계안" {
    !identifiers hierarchical
    !impliedRelationships false

    model {
        wod = softwareSystem "War Of Dimension" {
            client = container "WarOfDimension" "로그인 · 매칭 요청 · 전투" "C++ / DirectX 12" "Client"

            lobby = container "Lobby_Server" "세션 · 매칭 대기열" "Windows C++20" "Lobby" {
                matchmaking = component "매칭 처리기" "대기열 순서 · 요청 취소 · 매치 인계" "Lobby_Server" "Lobby"
                peers = component "PeerManager" "상대 등록 · 연결 준비 · 배정 후보" "ServerCore" "Peer"
                network = component "NetworkRuntime" "내부 수신 포트 · IOCP · 소켓 수명" "ServerCore" "Runtime"
                matchmaking -> peers "준비된 게임 서버 조회"
                peers -> network "내부 세션 사용"
            }

            game = container "Game_Server" "매치 슬롯 · 전투" "Windows C++20" "Game" {
                matches = component "매치 등록 처리기" "명단 등록 · 슬롯 예약과 반환" "Game_Server" "Game"
                peers = component "PeerManager" "로비 식별 · 연결 준비 · 재접속" "ServerCore" "Peer"
                network = component "NetworkRuntime" "비동기 발신 · IOCP · 소켓 수명" "ServerCore" "Runtime"
                matches -> peers "매치 처리기 등록"
                peers -> network "내부 세션 사용"
            }
        }

        wod.client -> wod.lobby "로그인 · 매칭" "클라이언트 TCP"
        wod.client -> wod.game "매치 입장 · 전투" "클라이언트 TCP"
        wod.game -> wod.lobby "내부 TCP" "mTLS" "PeerLink"
        wod.lobby.peers -> wod.game "매치 등록 및 결과 조회" "내부 TCP / mTLS"
        wod.game.peers -> wod.lobby "서버 상태와 매치 응답" "내부 TCP / mTLS"

        deploymentEnvironment "TwoByTwo" {
            deploymentNode "lobby-01" "" "클라이언트 수신 · 내부 수신" {
                containerInstance wod.lobby
            }
            deploymentNode "lobby-02" "" "클라이언트 수신 · 내부 수신" {
                containerInstance wod.lobby
            }
            deploymentNode "game-01" "" "클라이언트 수신 · 내부 발신" {
                containerInstance wod.game
            }
            deploymentNode "game-02" "" "클라이언트 수신 · 내부 발신" {
                containerInstance wod.game
            }
        }
    }

    views {
        properties {
            "structurizr.title" "false"
            "structurizr.description" "false"
            "structurizr.metadata" "false"
        }

        container wod "runtime-structure" "실행 단위와 내부 통신 경계" {
            include *
            autoLayout lr 260 135
        }
        deployment wod "TwoByTwo" "deployment-2x2" "로비 2대와 게임 서버 2대의 연결 예시" {
            include *
            autoLayout lr 460 180
        }
        component wod.lobby "lobby-components" "로비의 매칭·연결·I/O 책임" {
            include wod.lobby.matchmaking wod.lobby.peers wod.lobby.network
            autoLayout tb 145 125
        }
        component wod.game "game-components" "게임의 슬롯·연결·I/O 책임" {
            include wod.game.matches wod.game.peers wod.game.network
            autoLayout tb 145 125
        }

        styles {
            element "Element" {
                background #ecf1ef
                color #193432
                stroke #658481
                width 420
                height 230
                fontSize 32
            }
            element "Client" {
                background #f1f4f7
                stroke #607584
            }
            element "Lobby" {
                background #ddf2e9
                stroke #267965
            }
            element "Game" {
                background #e5eefb
                stroke #4d6e9e
            }
            element "Peer" {
                background #dce9e7
                stroke #497b72
            }
            element "Runtime" {
                background #f1f4f7
                stroke #607584
            }
            element "Deployment Node" {
                stroke #597471
                color #193432
            }
            relationship "Relationship" {
                color #526b73
                fontSize 28
                thickness 3
                width 255
                dashed false
            }
            relationship "PeerLink" {
                color #05655f
                thickness 4
                width 175
            }
        }
    }
}
