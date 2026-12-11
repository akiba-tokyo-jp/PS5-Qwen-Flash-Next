# Documentation

Start with these maintained guides. Dated reports preserve experiments at
their original scope; old "current" statements do not override
[project status](project-status.md).

## Understand and evaluate the project

| Guide | Contents |
| --- | --- |
| [Current status](project-status.md) | Selected configuration, OpenAI server baseline and remaining work |
| [Performance and validation](performance.md) | Request conditions, 17-case HTTP suite, matched rates and decisions |
| [Architecture](architecture.md) | SSD streaming, bounded expert/prefix caches, precision and ownership |
| [Getting started](getting-started.md) | Host checks, acquisition, OpenAI server builder and reproduction limits |
| [Application and monitor](application.md) | Headless OpenAI HTTP/SSE server, session ownership and monitoring |
| [Dependencies and licenses](dependencies-and-licenses.md) | Pins, distribution boundaries and notices |

## Work on the source

* [Contributing](../CONTRIBUTING.md)
* [Repository and branch maintenance](repository-maintenance.md)
* [Driver integration](driver-integration.md)
* [Native validation contract](native-validation.md)
* [Model transfer](model-transfer.md)
* [Expert-policy integration](expert-policy.md)
* [Required model operations](qwen-operation-coverage.md)

## Evidence and history

* [Completed R1/P1 and eight-candidate campaign](native-performance-comparisons-20261102.md)
  and [machine-readable evidence](native-performance-comparisons-20261102.json).
* [Source/stream refinements](source-capacity-and-stream-followups-20261104.md).
* [Strata review](strata-candidate-review-20261105.md) and
  [incomplete native follow-up](strata-validation-20261105.md).
* [Research archive index](archive/README.md) for earlier dated campaigns.

Private artifact paths in old receipts identify original evidence locations;
they are not downloadable assets or portable build instructions. Dated records
remain at stable paths so existing source/report links keep working.
